// SPDX-License-Identifier: BSD-2-Clause-Patent
// Physical, polled USB2 backend for the macOS 27.3 host-family ABI.
// No AppleUSBXHCI instance, VBUS/PD control, new mapping, placeholder
// descriptor, software input device, camera or boot-time publication.
// All IOKit-facing callbacks operate on data copies, never xHC rings.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include "OriginalUsbUvcABI.h"
#include "NxNativeHost.h"
#include "NxNativeBinding.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" void nx_host_family_init(void) __asm__("__GLOBAL__sub_I_NxNativeController.cpp");

namespace nx_usb::xhci::native {
struct Stage {
    unsigned generation=0,phase=0,error=0,ports=0,created=0,opened=0,posted=0,completed=0;
    unsigned cancelled=0,denied=0,misroute=0,raw=0,speed=0,active=0,claims=0;
    unsigned rejected=0,subclass=0;
    Counts hw{};
};
struct Owner {
    Work work{};
    void *request=nullptr,*pipe=nullptr;
    IOService *device=nullptr;
    IOWorkLoop *loop=nullptr;
    IOReturn abort=0;
};
struct Runtime;
struct Scoped {
    IOLock *l;
    explicit Scoped(IOLock *lock):l(lock) {IOLockLock(l);}
    ~Scoped(){IOLockUnlock(l);}
    Scoped(const Scoped &)=delete;
    Scoped &operator=(const Scoped &)=delete;
};
static bool launch(void (*entry)(void *,wait_result_t),Runtime *r) {
    thread_t t=nullptr;
    if (kernel_thread_start(entry,r,&t)!=KERN_SUCCESS) return false;
    thread_deallocate(t);
    return true;
}
static void attachEntry(void *,wait_result_t);
static void completeEntry(void *,wait_result_t);
static uint64_t microframes() {
    uint64_t n=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&n);
    return n/125000u;
}
struct Runtime {
    IOLock *lock=nullptr;
    Service service{};
    Stage stats{};
    Binding binding{};
    Mailbox box{};
    Owner owners[Depth]{};
    unsigned wake=0;
    thread_t creator=nullptr;
    bool closed=false,rootCall=false,portEnabled=true,draining=false;
    // The module is registered once. Every controller and root port
    // retain this generation until their final free, not just stop().
    // No old object may call into a reopened mailbox.
    unsigned objects=0;
    bool registered=false,boardClosed=false,retired=false;
    void join() {Scoped g(lock);++objects;}
    void leave() {
        Scoped g(lock);
        if (objects) --objects;
        else closeLocked(25);
    }
    bool drainedLocked(unsigned prior) const {
        if (!prior || stats.generation!=prior || !registered || !boardClosed || !retired ||
            objects || !closed || draining || creator || rootCall || stats.phase!=10 ||
            stats.error || stats.active || stats.posted!=stats.completed || box.count() ||
            binding.root() || binding.earlyDevice()) return false;
        for (const auto &a:owners)
            if (a.request || a.pipe || a.device || a.loop || a.work.ticket) return false;
        return true;
    }
    bool restart(unsigned prior,unsigned next) {
        Scoped g(lock);
        if (next<=prior || next>=0x80000000u || !drainedLocked(prior) || !box.restart()) return false;
        new (&binding) Binding();
        service.state.clear();
        stats={};
        closed=boardClosed=retired=false;
        portEnabled=true;
        prepare(next);
        return true;
    }
    static Runtime &from(void *o) {return *static_cast<Runtime *>(o);}
    void signal() {IOLockWakeup(lock,&wake,false);}
    void closeLocked(unsigned error) {
        if (error && !stats.error) stats.error=error;
        if (closed) return;
        closed=true;
        portEnabled=false;
        box.stop();
        signal();
    }
    void shutdown(unsigned error) {Scoped g(lock);closeLocked(error);}
    bool stage(unsigned n) {
        Scoped g(lock);
        if (!box.online()) return false;
        stats.phase=n;
        return true;
    }
    bool online() {Scoped g(lock);return box.online();}
    bool connected() {Scoped g(lock);return box.online() && portEnabled;}
    bool startRoot() {
        Scoped g(lock);
        if (!portEnabled || !box.online() || rootCall || binding.root()) return false;
        rootCall=true;
        return true;
    }
    void endRoot() {Scoped g(lock);rootCall=false;}
    bool publish(const Route &r) {
        {
            Scoped g(lock);
            if (closed || !box.publish(r)) return false;
            if (r.slot!=1) return true;
            stats.phase=2;
        }
        // Never initialize a kext, enter a workloop or wait for PM on
        // the board's hardware thread.
        if (launch(attachEntry,this)) return true;
        shutdown(2);return false;
    }
    void prepare(unsigned generation) {
        stats.generation=generation;
        stats.phase=1;
        service.portal={this,
            [](void *o,const Route &r) {return from(o).publish(r);},
            [](void *o,uint64_t c) {
                auto &rt=from(o);Scoped g(rt.lock);
                if (!rt.box.remove(c)) return false;
                rt.signal();
                return true;
            },
            [](void *o) {return from(o).online();},
            [](void *o,uint64_t turn,Work &w) {
                auto &rt=from(o);Scoped g(rt.lock);
                return rt.box.take(turn,w);
            },
            [](void *o,const Work &w,Result status,const uint8_t *p,unsigned n) {
                auto &rt=from(o);Scoped g(rt.lock);
                if (!rt.box.finish(w,status,p,n)) return false;
                if (status!=Result::Pending) rt.signal();
                return true;
            },
            [](void *o){from(o).shutdown(0);},
            [](void *o,const Counts &c){auto &rt=from(o);Scoped g(rt.lock);rt.stats.hw=c;}
        };
    }
    void cancelLocked(void *pipe,IOService *device,IOReturn reason) {
        for (auto &a:owners)
            if (a.request && (!pipe || a.pipe==pipe) && (!device || a.device==device) &&
                box.cancel(a.work)) {
                if (!a.abort) ++stats.cancelled;
                a.abort=reason?reason:kIOReturnAborted;
            }
        signal();
    }
    IOReturn abortPipe(void *pipe,IOReturn reason,bool close) {
        Scoped g(lock);
        if (!pipe) return kIOReturnBadArgument;
        if (close) binding.close(pipe);
        cancelLocked(pipe,nullptr,reason);
        return kIOReturnSuccess;
    }
    IOReturn destroy(IOService *dev) {
        Scoped g(lock);
        if (!dev) return kIOReturnBadArgument;
        const auto c=binding.device(dev);
        const bool early=dev==binding.earlyDevice();
        if (binding.disable(dev)) {
            cancelLocked(nullptr,dev,kIOReturnNoDevice);
            if (c>1) for (auto &a:owners) if (a.request) {
                const auto *r=box.find(a.work.request.cookie);
                if (r && r->parent==c && box.cancel(a.work)) {
                    if (!a.abort) ++stats.cancelled;
                    a.abort=kIOReturnNoDevice;
                }
            }
            if (!early && stats.active) --stats.active;
            if (c==1 && !closed) closeLocked(21);
        }
        return kIOReturnSuccess;
    }
    IOReturn enqueue(IOService *controller,void *req) {
        if (!req) return kIOReturnBadArgument;
        IOService *dev=uvc_req_get_device(req);
        if (!dev) return kIOReturnBadArgument;
        void *pipe=uvc_req_get_pipe(req);
        Request r{};
        Route physical{};
        {
            Scoped g(lock);
            if (!binding.resolve(box,dev,pipe,r)) return kIOReturnNoDevice;
            physical=*box.find(r.cookie);
        }
        if (!r.ep) {
            const auto *setup=static_cast<const uint8_t *>(uvc_req_get_setup(req));
            if (!setup) return kIOReturnBadArgument;
            r.setup=SetupPacket::read(setup);
        }
        const auto ioLength=uvc_req_get_io_length(req);
        auto *buf=uvc_req_get_buffer(req);
        if ((r.ep || r.setup.length) && (!buf || !ioLength || buf->getLength()<ioLength))
            return kIOReturnBadArgument;
        if (ioLength>65535 || (!r.ep && r.setup.length>ioLength)) return kIOReturnBadArgument;
        r.capacity=ioLength;
        if (r.output()) {
            if (!r.indicator(physical)) { Scoped g(lock);++stats.denied;return kIOReturnUnsupported; }
            if (!buf || buf->readBytes(0,&r.lights,1)!=1) return kIOReturnBadArgument;
            if (r.lights>31) { Scoped g(lock);++stats.denied;return kIOReturnUnsupported; }
        }
        auto *wl=dev->getWorkLoop();
        if (!wl) wl=controller->getWorkLoop();
        if (!wl) return kIOReturnNotReady;
        // AppleUSBIORequest remains owned by the family until complete.
        // Pin its work loop and target for the entire queued lifetime.
        dev->retain();
        wl->retain();
        IOReturn rc=kIOReturnNoResources;
        {
            Scoped g(lock);
            Work w{};
            Request again{};
            bool duplicate=false;
            for (const auto &a:owners) if (a.request==req) duplicate=true;
            if (duplicate) rc=kIOReturnBusy;
            else if (!binding.resolve(box,dev,pipe,again) ||
                    again.cookie!=r.cookie || again.ep!=r.ep) rc=kIOReturnNoDevice;
            else if (!binding.allowed(dev,r)) rc=kIOReturnNotReady;
            else if (box.post(r,w)) {
                owners[w.index]={w,req,pipe,dev,wl,0};
                ++stats.posted;
                return kIOReturnSuccess;
            }
            ++stats.denied;
        }
        wl->release();dev->release();
        return rc;
    }
    static IOReturn translate(Result rc) {
        switch(rc) {
        case Result::Done: return kIOReturnSuccess;
        case Result::Gone: return kIOReturnNoDevice;
        case Result::Cancel: return kIOReturnAborted;
        case Result::Limit: return kIOReturnNoResources;
        case Result::Unsupported: return kIOReturnUnsupported;
        default:return kIOReturnIOError;
        }
    }
    // Only called with the destination workloop gate held. The worker
    // retained the loop before releasing the lock. Aborts, disconnects and
    // destruction are allowed to invalidate the ticket in the meantime.
    static IOReturn complete(OSObject *,void *ctx,void *ticket,void *,void *) {
        auto &rt=from(ctx);
        const auto w=*static_cast<const Work *>(ticket);
        Reply reply{};
        Owner a{};
        {
            Scoped g(rt.lock);
            if (w.index>=Depth || rt.owners[w.index].work.ticket!=w.ticket ||
                !rt.box.pop(w,reply)) return kIOReturnSuccess;
            a=rt.owners[w.index];rt.owners[w.index]={};
            ++rt.stats.completed;
            if (reply.status==Result::Unsupported) {
                ++rt.stats.rejected;
                // Only the setup kind, never descriptor contents or input.
                rt.stats.subclass=(unsigned(w.request.setup.type)<<8)|w.request.setup.command;
            }
        }
        auto status=a.abort?a.abort:translate(reply.status);
        unsigned n=0;
        if (!status && w.request.output()) {
            // Never overwrite the caller's outbound memory.
            if (reply.bytes==1 && w.request.capacity==1) n=1;
            else status=kIOReturnIOError;
        } else if (!status && reply.bytes) {
            auto *buf=uvc_req_get_buffer(a.request);
            if (buf && reply.bytes<=uvc_req_get_io_length(a.request) &&
                reply.bytes<=buf->getLength() && buf->writeBytes(0,reply.data,reply.bytes)==reply.bytes)
                n=reply.bytes;
            else status=kIOReturnIOError;
        }
        reply.erase();
        uvc_req_set_status(a.request,status);
        uvc_req_set_bytes_transferred(a.request,n);
        uvc_req_set_timestamp(a.request,mach_absolute_time());
        uvc_req_complete(a.request);
        a.loop->release();a.device->release();
        return kIOReturnSuccess;
    }
    void drain() {
        unsigned failures=0;
        for (;;) {
            Work ready{};
            IOWorkLoop *wl=nullptr;
            {
                Scoped g(lock);
                while (!box.ready(ready)) {
                    if (closed && !box.count()) {draining=false;signal();return;}
                    AbsoluteTime until{};
                    clock_interval_to_deadline(200,kMillisecondScale,&until);
                    (void)IOLockSleepDeadline(lock,&wake,until,THREAD_UNINT);
                }
                wl=owners[ready.index].loop;
                wl->retain();
            }
            const auto rc=wl->runAction(complete,wl,this,&ready);
            wl->release();
            if (rc==kIOReturnSuccess) {failures=0;continue;}
            // XNU's runAction normally returns exactly the callback
            // status. An overriding work loop may refuse the gate. Close
            // hardware immediately. Never call the completion ungated,
            // terminate its provider or spin if the gate stays unavailable.
            shutdown(22);
            if (++failures==4) {
                Scoped g(lock);
                draining=false;
                signal();
                return;
            }
            IOSleep(20u<<failures);
        }
    }
};
static uint32_t claimed;
alignas(Runtime) static uint8_t storage[sizeof(Runtime)];
static Runtime *active;
static Runtime *current() {return __atomic_load_n(&active,__ATOMIC_ACQUIRE);}
static void completeEntry(void *o,wait_result_t) {
    Runtime::from(o).drain();
    thread_terminate(current_thread());
}
} // namespace nx_usb::xhci::native

namespace nxb = nx_usb::xhci::native;
class NxNativePort : public AppleUSBHostPort {
    OSDeclareDefaultStructors(NxNativePort)
public:
    nxb::Runtime *rt=nullptr;
    void free() override {
        auto *owner=rt;
        AppleUSBHostPort::free();
        if (owner) owner->leave();
    }
    IOReturn PORT_POWER_OFF() override {
        nxb::Scoped g(rt->lock);
        rt->portEnabled=false;
        if (rt->binding.root() && !rt->closed) rt->closeLocked(23);
        return kIOReturnSuccess;
    }
    IOReturn PORT_POWER_ON() override {
        nxb::Scoped g(rt->lock);
        if (!rt->box.online()) return kIOReturnNoDevice;
        rt->portEnabled=true;
        return kIOReturnSuccess;
    }
    IOReturn PORT_SUSPEND() override {return kIOReturnUnsupported;}
    IOReturn PORT_RESUME() override {return rt->connected()?kIOReturnSuccess:kIOReturnNoDevice;}
    IOService *PORT_RESET_AND_CREATE_DEVICE(uint32_t options) override {
        // The verified reset and address already belong to this root.
        // A second reset would invalidate the owner's hub configuration.
        if (!rt->startRoot()) return nullptr;
        auto *dev=this->PORT_CREATE_DEVICE(options);
        rt->endRoot();
        return dev;
    }
    IOReturn PORT_GET_STATUS_GATED(uint32_t &status) override {
        status|=this->PORT_GET_PORT_TYPE();
        if (rt->connected()) status|=0x1300u; // Present, enabled, high speed
        return kIOReturnSuccess;
    }
    uint32_t PORT_GET_SPEED() override {return rt->connected()?2u:8u;}
};
OSDefineMetaClassAndStructors(NxNativePort, AppleUSBHostPort)

class NxNativeController : public AppleUSBHostController {
    OSDeclareDefaultStructors(NxNativeController)
    using Base=AppleUSBHostController;
    struct Arguments {
        const void *endpoint,*configuration;
        IOService *device,*interface;
    };
public:
    nxb::Runtime *rt=nullptr;
    NxNativePort *rootPort=nullptr;
    bool creatingPorts=false;
    bool start(IOService *parent) override {
        if (!rt || !rt->online() || !Base::start(parent)) return false;
        if (!rootPort && HC_CREATE_PORTS()!=kIOReturnSuccess) {Base::stop(parent);return false;}
        return true;
    }
    void stop(IOService *parent) override {
        if (rt) rt->shutdown(0);
        Base::stop(parent);
    }
    void free() override {
        if (rootPort) {rootPort->release();rootPort=nullptr;}
        auto *owner=rt;
        Base::free();
        if (owner) owner->leave();
    }
    IOReturn HC_CREATE_PORTS() override {
        if (!rt || !rt->online()) return kIOReturnNotReady;
        if (rootPort) return kIOReturnSuccess;
        if (creatingPorts) return kIOReturnBusy;
        creatingPorts=true;
        IOReturn rc=Base::HC_CREATE_PORTS();
        if (rc!=kIOReturnSuccess) {creatingPorts=false;return rc;}
        uint32_t index=1;
        auto *d=OSDictionary::withCapacity(4);
        auto *n=OSData::withBytes(&index,sizeof index);
        auto *loc=OSNumber::withNumber(nxb::Binding::Root,32);
        // USB-C connector, this controller only exposes the USB2 wire.
        auto *kind=OSNumber::withNumber(9ULL,32);
        auto *p=new NxNativePort;
        rc=kIOReturnNoMemory;
        if (d && n && loc && kind && p && d->setObject("usb-port-number",n) &&
            d->setObject("port",n) && d->setObject("locationID",loc) && d->setObject("UsbConnector",kind)) {
            rt->join();p->rt=rt;
            if (p->init(d) && p->attach(this)) {
                if (p->start(this)) {
                    rootPort=p;
                    {nxb::Scoped g(rt->lock);++rt->stats.ports;}
                    p->registerService();
                    rc=kIOReturnSuccess;
                } else p->detach(this);
            }
        }
        if (p && !rootPort) p->release();
        if (kind) kind->release();
        if (loc) loc->release();
        if (n) n->release();
        if (d) d->release();
        creatingPorts=false;
        return rc;
    }
    IOService *HC_CREATE_DEVICE(uint32_t speed,uint32_t route,uint32_t options) override {
        nxb::Route plan{};
        {
            nxb::Scoped g(rt->lock);
            if (rt->creator || !rt->binding.reserve(rt->box,speed,route,rt->rootCall,plan)) {
                ++rt->stats.misroute;rt->stats.raw=route;rt->stats.speed=speed;
                return nullptr;
            }
            rt->creator=current_thread();
            ++rt->stats.claims;
        }
        // Low speed is zero, not a missing speed. Never synthesize an
        // address. Use exactly the address installed by Address Device.
        auto *dev=this->HC_CREATE_IOUSB_DEVICE(speed,uint16_t(plan.address),options);
        const unsigned addr=dev?uvc_dev_get_address(dev):0;
        {
            nxb::Scoped g(rt->lock);
            auto *early=static_cast<IOService *>(rt->binding.earlyDevice());
            rt->creator=nullptr;
            if (rt->binding.bind(rt->box,plan.cookie,addr==plan.address?dev:nullptr)) {
                ++rt->stats.created;++rt->stats.active;
                return dev;
            }
            if (early) rt->cancelLocked(nullptr,early,kIOReturnNoDevice);
        }
        if (dev) dev->release();
        return nullptr;
    }
    IOReturn HC_DESTROY_DEVICE(IOService *dev) override {return rt->destroy(dev);}
    IOReturn HC_CREATE_PIPE_GATED(void *args,void **out) override {
        if (!args || !out) return kIOReturnBadArgument;
        *out=nullptr;
        const auto &a=*static_cast<const Arguments *>(args);
        if (!a.device) return kIOReturnBadArgument;
        const unsigned addr=uvc_dev_get_address(a.device);
        const auto *desc=static_cast<const uint8_t *>(a.endpoint);
        nxb::Route r{};
        {
            nxb::Scoped g(rt->lock);
            if (rt->creator && rt->creator==current_thread() && !a.configuration && !a.interface &&
                !rt->binding.device(a.device))
                rt->binding.early(rt->box,a.device,addr,desc);
            if (rt->binding.earlyDevice()==a.device &&
                (rt->creator!=current_thread() || a.configuration || a.interface)) return kIOReturnNotReady;
            auto *p=rt->box.find(rt->binding.device(a.device));
            if (!p) return kIOReturnNoDevice;
            r=*p;
        }
        unsigned ep=0;
        if (addr!=r.address || !nxb::Binding::endpoint(r,desc,ep))
            return kIOReturnUnsupported;
        void *pipe=uvc_pipe_create(a.endpoint,a.configuration,this,a.device,a.interface,
                                   uint8_t(r.appleSpeed()),uint16_t(r.address));
        if (!pipe) return kIOReturnNoMemory;
        {
            nxb::Scoped g(rt->lock);
            if (rt->binding.open(rt->box,a.device,pipe,r.cookie,ep)) {
                *out=pipe;++rt->stats.opened;
                return kIOReturnSuccess;
            }
        }
        static_cast<OSObject *>(pipe)->release();
        return kIOReturnNoDevice;
    }
    IOReturn HC_IO_GATED(void *req) override {return rt->enqueue(this,req);}
    IOReturn HC_ABORT_PIPE_GATED(void *pipe,IOReturn status,IOService *) override {
        return rt->abortPipe(pipe,status,false);
    }
    IOReturn HC_CLOSE_PIPE_GATED(void *pipe) override {
        return rt->abortPipe(pipe,kIOReturnAborted,true);
    }
    IOReturn HC_CLEAR_PIPE_STALL_GATED(void *) override {return kIOReturnUnsupported;}
    IOReturn HC_SUSPEND_PIPES_GATED(void *) override {return kIOReturnUnsupported;}
    IOReturn HC_RESUME_PIPES_GATED(void *) override {return rt->online()?kIOReturnSuccess:kIOReturnNoDevice;}
    IOReturn HC_ADJUST_PIPE_GATED(void *,void *) override {
        // The owner already evaluated EP0 after bMaxPacketSize0. Pipe
        // descriptors never control an endpoint context or DMA address.
        return rt->online()?kIOReturnSuccess:kIOReturnNoDevice;
    }
    IOReturn HC_ENABLE_STREAMS_GATED(void *) override {return kIOReturnUnsupported;}
    IOReturn HC_DISABLE_STREAMS_GATED(void *) override {return kIOReturnUnsupported;}
    IOReturn HC_CREATE_STREAM_GATED(void *,void *,uint32_t,void **) override {return kIOReturnUnsupported;}
    IOReturn HC_ABORT_STREAM_GATED(void *,IOReturn) override {return kIOReturnUnsupported;}
    IOReturn HC_CLOSE_STREAM_GATED(void *) override {return kIOReturnUnsupported;}
    void *HC_GET_DMA_COMMAND(uint32_t,uint32_t) override {return nullptr;}
    bool HC_FILTER_OCCURRED(void *) override {return false;}
    void HC_INTERRUPT_OCCURRED(void *,int) override {}
    uint64_t HC_GET_RAW_MICROFRAME() override {return nxb::microframes();}
    uint64_t HC_MAKE_MICROFRAME(uint64_t n,uint64_t) const override {return n;}
    IOReturn HC_GEN_REF_MICROFRAME(uint64_t &t) override {
        t=nxb::microframes();return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(NxNativeController, AppleUSBHostController)

namespace nx_usb::xhci::native {
static OSDictionary *properties() {
    auto *d=OSDictionary::withCapacity(2);
    const uint32_t one=1;
    auto *n=OSData::withBytes(&one,sizeof one);
    auto *loc=OSNumber::withNumber(Binding::Bus,32);
    const bool ok=d && n && loc && d->setObject("port-count",n) && d->setObject("locationID",loc);
    if (n) n->release();
    if (loc) loc->release();
    if (!ok && d) {d->release();d=nullptr;}
    return d;
}
static bool promote(IOService *service,Runtime &rt) {
    if (!rt.online()) return false;
    if (service->getPowerState()>=3) return true;
    // Only host-family PM state. No physical PD, PHY or power write.
    (void)service->powerStateWillChangeTo(kIOPMPowerOn,3,service);
    const auto rc=service->setPowerState(3,service);
    (void)service->powerStateDidChangeTo(kIOPMPowerOn,3,service);
    return (rc==kIOReturnSuccess || service->getPowerState()>=3) && rt.online();
}
static bool verifyFamily(const char *name,unsigned bytes) {
    const auto *symbol=OSSymbol::withCString(name);
    if (!symbol) return false;
    const auto *meta=OSMetaClass::getMetaClassWithName(symbol);
    symbol->release();
    return meta && meta->getClassSize()==bytes;
}
static unsigned bringUp(Runtime &rt,IOService *&nub,NxNativeController *&hc) {
    if (!rt.stage(3)) return 0;
    bool load=false;
    {Scoped g(rt.lock);load=!rt.registered;}
    if (load) {
        (void)OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBCommon");
        (void)OSKextLoadKextWithIdentifier("com.apple.iokit.IOUSBHostFamily");
    }
    if (!verifyFamily("AppleUSBHostController",sizeof(AppleUSBHostController)) ||
        !verifyFamily("AppleUSBHostPort",sizeof(AppleUSBHostPort))) return 3;
    if (!rt.stage(4)) return 0;
    if (load) {
        void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (!handle) return 4;
        nx_host_family_init();
        if (OSMetaClass::postModLoad(handle)) return 5;
        Scoped g(rt.lock);
        rt.registered=true;
    }
    if (!rt.stage(5)) return 0;
    IOService *platform=IOService::getPlatform();
    if (!platform) return 6;
    auto *provider=new IOService;
    if (!provider) return 7;
    if (!provider->init() || !provider->attach(platform)) {provider->release();return 7;}
    provider->setName("nx729j-physical-usb2");
    if (!provider->start(platform)) {provider->detach(platform);provider->release();return 8;}
    nub=provider;
    static IOPMPowerState levels[2]={
        {1,0,0,0,0,0,0,0,0,0,0,0},
        {1,kIOPMDeviceUsable,kIOPMPowerOn,0,0,0,0,0,0,0,0,0}
    };
    provider->PMinit();
    platform->joinPMtree(provider);
    if (provider->registerPowerDriver(provider,levels,2)!=kIOReturnSuccess) return 9;
    provider->makeUsable();
    provider->changePowerStateTo(1);
    provider->changePowerStateToPriv(1);
    if (!rt.stage(6)) return 0;
    auto *props=properties();
    if (!props) return 10;
    auto *c=new NxNativeController;
    if (c) {rt.join();c->rt=&rt;}
    const bool init=c && c->init(props);
    props->release();
    if (!init || !c->attach(provider)) {if (c) c->release();return 11;}
    {
        Scoped g(rt.lock);
        rt.draining=true;
    }
    if (!launch(completeEntry,&rt)) {
        {Scoped g(rt.lock);rt.draining=false;}
        c->detach(provider);c->release();return 12;
    }
    if (!c->start(provider)) {c->detach(provider);c->release();return 13;}
    hc=c;
    if (!rt.stage(7)) return 0;
    c->registerService();
    for (unsigned j=0;j<20 && rt.online() && c->getPowerState()<3;++j) IOSleep(10);
    if (!rt.online()) return 0;
    if (!promote(c,rt)) return 14;
    if (!c->rootPort || !promote(c->rootPort,rt)) return 15;
    if (!rt.stage(8)) return 0;
    bool reset=false;
    {
        Scoped g(rt.lock);
        reset=rt.box.online() && !rt.rootCall && !rt.binding.root();
    }
    if (reset && uvc_port_reset(c->rootPort,0,0)!=kIOReturnSuccess) return 16;
    rt.stage(9);
    return 0;
}
static void retire(Runtime &rt,IOService *nub,NxNativeController *hc) {
    bool ok=hc && nub;
    if (hc) {if (!hc->terminate()) ok=false;hc->release();}
    if (nub) {if (!nub->terminate()) ok=false;nub->release();}
    Scoped g(rt.lock);
    if (!ok && !rt.stats.error) rt.stats.error=24;
    rt.retired=ok && rt.stats.phase==9;
    if (!rt.stats.error) rt.stats.phase=10;
}
static void attachEntry(void *o,wait_result_t) {
    auto &rt=Runtime::from(o);
    IOService *nub=nullptr;
    NxNativeController *hc=nullptr;
    const auto error=bringUp(rt,nub,hc);
    if (error) rt.shutdown(error);
    bool held=false;
    {
        Scoped g(rt.lock);
        while (!rt.closed || rt.draining) {
            AbsoluteTime until{};
            clock_interval_to_deadline(500,kMillisecondScale,&until);
            (void)IOLockSleepDeadline(rt.lock,&rt.wake,until,THREAD_UNINT);
        }
        held=rt.box.count()!=0;
    }
    // Keep a rejected gate's offline target and bounded references
    // pinned until reboot. Hardware revocation does not depend on this.
    if (held) {thread_terminate(current_thread());return;}
    // No outstanding requests. The board is free to revoke hardware
    // independently of service termination and PM.
    retire(rt,nub,hc);
    thread_terminate(current_thread());
}
} // namespace nx_usb::xhci::native

// A single owner, allocation and host-family registration per boot.
// Re-enter only after both board and IOKit have retired the same owner.
extern "C" nxb::Service *nx_native_open(unsigned generation) {
    uint32_t empty=0;
    if (generation<2 || !__atomic_compare_exchange_n(&nxb::claimed,&empty,1,false,
        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return nullptr;
    auto *r=new(nxb::storage) nxb::Runtime();
    r->lock=IOLockAlloc();
    if (!r->lock) return nullptr;
    r->prepare(generation);
    __atomic_store_n(&nxb::active,r,__ATOMIC_RELEASE);
    return &r->service;
}
extern "C" bool nx_native_drained(unsigned prior) {
    auto *r=nxb::current();
    if (!r) return false;
    nxb::Scoped g(r->lock);
    return r->drainedLocked(prior);
}
extern "C" nxb::Service *nx_native_reopen(unsigned prior,unsigned generation) {
    auto *r=nxb::current();
    return r && r->restart(prior,generation)?&r->service:nullptr;
}
extern "C" void nx_native_end(unsigned generation) {
    auto *r=nxb::current();
    if (!r) return;
    nxb::Scoped g(r->lock);
    if (r->stats.generation==generation) {
        r->boardClosed=true;
        r->closeLocked(r->stats.phase==1?1:0);
    }
}
extern "C" int nx_native_text(char *out,unsigned capacity) {
    if (!out || !capacity) return 0;
    nxb::Stage a{};
    unsigned pending=0;
    auto *r=nxb::current();
    bool live=false;
    if (r) {
        nxb::Scoped g(r->lock);
        a=r->stats;pending=r->box.count();live=r->box.online();
    }
    return snprintf(out,capacity,
        "native=%s gen=%u phase=%u err=%u port=%u claims=%u devices=%u active=%u pipes=%u "
        "pending=%u requests=%u completed=%u aborted=%u denied=%u route_err=%u route=%08x speed=%u "
        "unsupported=%u setup=%04x ports=%u addressed=%u isolated=%u selected=%u input=%u lost=%u "
        "controls=%u bitmap=%u blocked=%u stale=%u keys=%u mouse=%u",
        live?"running":a.error?"failed":a.generation?"closed":"idle",a.generation,a.phase,a.error,
        a.ports,a.claims,a.created,a.active,a.opened,pending,a.posted,a.completed,a.cancelled,a.denied,
        a.misroute,a.raw,a.speed,a.rejected,a.subclass,a.hw.ports,a.hw.address,a.hw.isolates,a.hw.selected,
        a.hw.online,a.hw.lost,a.hw.control,a.hw.bitmap,a.hw.blocked,a.hw.stale,a.hw.keys,a.hw.mouse);
}
