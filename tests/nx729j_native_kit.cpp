// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NxNativeController.cpp"
#define main transportCases
#include "nx729j_hid_transfer.cpp"
#undef main

// Test only. IOKit enters the same adapter, which in turn drives the
// real transfer implementation through the independent xHC simulator.
static IOLock latch{};
static IOService platform{};
static IOWorkLoop loop{};
static bool gated=false,wrongClass=false;
static unsigned gateFailure=0;
static unsigned registered=0,created=0,woken=0,started=0,resetCount=0;
static uint64_t tickCount=0;
static NxNativeController *hc=nullptr;
static IOService *hubDevice=nullptr;
static bool selfClosing=false;
static nxb::Work lastTicket{};
static unsigned classLoads=0;
kmod_info_t g_kernel_kmod_info{"nx-test"};
static unsigned memory=0;
void *operator new(size_t,void *p) noexcept {return p;}
void *operator new(size_t n){auto *p=malloc(n);assert(p);++memory;return p;}
void operator delete(void *p) noexcept {if (p) {--memory;free(p);}}
void operator delete(void *p,size_t) noexcept {::operator delete(p);}
IOLock *IOLockAlloc() {return &latch;}
void IOLockLock(IOLock *l) {assert(!l->held);l->held=1;}
void IOLockUnlock(IOLock *l) {assert(l->held);l->held=0;}
void IOLockWakeup(IOLock *l,void *,bool) {assert(l->held);++woken;}
int IOLockSleepDeadline(IOLock *,void *,uint64_t,int) {assert(false);return 0;}
uint64_t mach_absolute_time(){return ++tickCount;}
void absolutetime_to_nanoseconds(uint64_t v,uint64_t *n) {*n=v*125000;}
void clock_interval_to_deadline(unsigned n,unsigned unit,uint64_t *p){*p=n*unit;}
void IOSleep(unsigned){assert(!latch.held);}
void OSKextLoadKextWithIdentifier(const char *s){assert(!latch.held && strstr(s,"USB"));++classLoads;}
int kernel_thread_start(void (*entry)(void *,int),void *p,thread_t *t){
    assert(!latch.held && p==nxb::current() && started<2);
    assert(entry==(started?nxb::completeEntry:nxb::attachEntry));
    ++started;*t=p;return KERN_SUCCESS;
}
void thread_deallocate(thread_t t){assert(t);}
void thread_terminate(thread_t){}
static int threads[2];
static bool foreignThread=false;
thread_t current_thread(){return &threads[unsigned(foreignThread)];}
void *OSMetaClass::preModLoad(const char *s) {assert(!strcmp(s,"nx-test"));return &latch;}
int OSMetaClass::postModLoad(void *h) {assert(h==&latch && registered==1);return 0;}
extern "C" void nx_host_family_init(){++registered;}
const OSSymbol *OSSymbol::withCString(const char *s){static OSSymbol sym{};sym.text=s;return &sym;}
void OSSymbol::release() const {}
const OSMetaClass *OSMetaClass::getMetaClassWithName(const OSSymbol *s) {
    static OSMetaClass meta{};
    assert(!strcmp(s->text,"AppleUSBHostPort") || !strcmp(s->text,"AppleUSBHostController"));
    meta.size=wrongClass?1:!strcmp(s->text,"AppleUSBHostController")?
        sizeof(AppleUSBHostController):sizeof(AppleUSBHostPort);
    return &meta;
}
OSData *OSData::withBytes(const void *p,size_t n){assert(n==4 && *(const unsigned *)p==1);return new OSData;}
OSNumber *OSNumber::withNumber(uint64_t v,unsigned bits){
    assert((v==9 || v==nxb::Binding::Root || v==nxb::Binding::Bus) && bits==32);
    return new OSNumber;
}
OSDictionary *OSDictionary::withCapacity(unsigned){return new OSDictionary;}
bool OSDictionary::setObject(const char *,OSObject *v) {return v!=nullptr;}
IOReturn IOWorkLoop::runAction(Action a,OSObject *owner,void *b,void *c,void *d,void *e){
    assert(!gated && !latch.held && this==&loop && owner==this);
    if (gateFailure) {--gateFailure;return kIOReturnIOError;}
    gated=true;auto rc=a(owner,b,c,d,e);gated=false;
    return rc;
}
static bool shortLed=false;
size_t IOMemoryDescriptor::readBytes(uint64_t off,void *p,size_t n){
    assert(!latch.held && !off && n==1 && n<=size);
    if (shortLed) return 0;
    memcpy(p,data,n);return n;
}
size_t IOMemoryDescriptor::writeBytes(uint64_t off,const void *p,size_t n){
    assert(gated && !latch.held && n+off<=size);memcpy(data+off,p,n);return n;
}
IOService *IOService::getPlatform(){return &platform;}
void IOService::setName(const char *s) {assert(!strcmp(s,"nx729j-physical-usb2"));}
void IOService::PMinit(){}
void IOService::joinPMtree(IOService *){}
IOReturn IOService::registerPowerDriver(IOService *,IOPMPowerState *,unsigned n){assert(n==2);return 0;}
void IOService::makeUsable(){}
void IOService::changePowerStateTo(unsigned n){assert(n==1);}
void IOService::changePowerStateToPriv(unsigned n){assert(n==1);}
unsigned IOService::getPowerState(){return 3;}
void IOService::detach(IOService *){}

struct Pipe;
static Pipe *earlyPipe=nullptr;
static void earlyDefault(IOService *);
IOService *mock_device(uint32_t speed,uint16_t addr,uint32_t options) {
    assert(!latch.held && addr && addr<=5 && !options);
    assert((addr==1 && speed==2) || (addr==2 && speed==(created>=2?2u:0u)) ||
           (addr==3 && speed==0 && created>=3));
    ++created;
    auto *d=new IOService;d->addr=addr;d->gate=&loop;
    if (addr==2 && speed==0) earlyDefault(d);
    return d;
}
IOService *mock_port(uint32_t n) {
    assert(hc && !latch.held);return hc->HC_CREATE_DEVICE(2,nxb::Binding::Root,n);
}
struct Pipe:OSObject {const void *desc;};
struct Request {
    IOService *dev;
    void *pipe;
    nxb::SetupPacket setup;
    IOMemoryDescriptor buf{};
    unsigned n;
    unsigned done=0,bytes=0;
    IOReturn status=0;
    uint64_t time=0;
    Request(IOService *d,void *p,nxb::SetupPacket s={},unsigned len=0)
        :dev(d),pipe(p),setup(s),n(len?len:s.length) {}
};
extern "C" {
void *uvc_req_get_pipe(const void *p){return static_cast<const Request *>(p)->pipe;}
IOService *uvc_req_get_device(const void *p){return static_cast<const Request *>(p)->dev;}
void uvc_req_complete(void *p){
    auto &r=*static_cast<Request *>(p);
    assert(!latch.held && gated && !r.done && r.time && r.bytes<=r.n);
    ++r.done;
    if (selfClosing) {
        selfClosing=false;
        assert(!hc->HC_CLOSE_PIPE_GATED(r.pipe));
    }
}
IOMemoryDescriptor *uvc_req_get_buffer(const void *p){return &static_cast<Request *>(const_cast<void *>(p))->buf;}
uint32_t uvc_req_get_io_length(const void *p){return static_cast<const Request *>(p)->n;}
const void *uvc_req_get_setup(const void *p){return &static_cast<const Request *>(p)->setup;}
void uvc_req_set_status(void *p,IOReturn v){static_cast<Request *>(p)->status=v;}
void uvc_req_set_bytes_transferred(void *p,uint32_t n){static_cast<Request *>(p)->bytes=n;}
void uvc_req_set_timestamp(void *p,uint64_t t){static_cast<Request *>(p)->time=t;}
uint16_t uvc_dev_get_address(const IOService *d){return uint16_t(d->addr);}
void *uvc_pipe_create(const void *ep,const void *,AppleUSBHostController *c,IOService *d,IOService *,
                      uint8_t speed,uint16_t addr){
    assert(c==hc && d->addr==addr && (addr==1 || (addr==2 && created>=3) ? speed==2 : !speed));
    auto *p=new Pipe;p->desc=ep;return p;
}
const void *uvc_pipe_get_ep_desc(void *p,uint32_t){return static_cast<Pipe *>(p)->desc;}
IOReturn uvc_port_reset(IOService *p,uint32_t delay,uint32_t reason) {
    assert(!delay && !reason && !latch.held && !resetCount++ && hc && hc->rootPort==p);
    auto *port=static_cast<NxNativePort *>(p);
    assert(!port->PORT_POWER_ON() && port->PORT_GET_SPEED()==2);
    hubDevice=port->PORT_RESET_AND_CREATE_DEVICE(0);
    assert(hubDevice && !port->PORT_RESET_AND_CREATE_DEVICE(0));
    return 0;
}
}

static Pipe *openPipe(IOService *d,const uint8_t *ep,bool ok=true){
    struct Args {const void *ep,*cfg;IOService *device,*interface;} args{ep,nullptr,d,nullptr};
    void *p=nullptr;
    IOReturn rc=hc->HC_CREATE_PIPE_GATED(&args,&p);
    assert((rc==0)==ok && bool(p)==ok);
    return static_cast<Pipe *>(p);
}
static void earlyDefault(IOService *d) {
    uint8_t in[]{7,5,0x81,3,8,0,10};
    static uint8_t ep0[]{7,5,0,0,8,0,0};
    foreignThread=true;openPipe(d,nullptr,false);foreignThread=false;
    d->addr=3;openPipe(d,nullptr,false);d->addr=2;
    openPipe(d,in,false);
    earlyPipe=openPipe(d,ep0);
    assert(earlyPipe && hc->rt->binding.earlyDevice()==d);
    openPipe(d,in,false);openPipe(d,nullptr,false);
    IOService other{};other.addr=2;
    openPipe(&other,nullptr,false);
    Request change(d,earlyPipe,{0,9,1,0,0});
    assert(hc->HC_IO_GATED(&change)==kIOReturnNotReady && !hc->rt->box.count());
    Request random(d,earlyPipe,{0x80,6,0x200,0,9});
    assert(hc->HC_IO_GATED(&random)==kIOReturnNotReady && !hc->rt->box.count());
    Request desc(d,earlyPipe,{0x80,6,0x100,0,8});
    assert(!hc->HC_IO_GATED(&desc));
    nxb::Work work{};
    assert(hc->rt->box.take(123,work));
    assert(work.request.cookie==hc->rt->binding.device(d) && !work.request.ep);
    assert(!hc->HC_ABORT_PIPE_GATED(earlyPipe,0,nullptr));
    assert(!hc->rt->box.finish(work,nxb::Result::Done,nullptr,0));
    assert(!loop.runAction(nxb::Runtime::complete,&loop,hc->rt,&work));
    assert(desc.done && desc.status==kIOReturnAborted && !desc.bytes);
}
struct ModelKit {
    Setup host;
    nxb::Runtime &rt;
    nxb::Engine<Transport<Model>,nxb::Portal> engine;
    uint64_t time=0;
    IOService *nub=nullptr;
    explicit ModelKit(nxb::Runtime &r):rt(r),engine(host.tx,rt.service.portal,rt.service.state) {
        host.hw.nativeMode();
        const auto gen=rt.stats.generation;
        const bool again=gen!=Model::generation;
        assert(!started && !created && !resetCount && !rt.objects);
        assert(registered==unsigned(again) && host.start(gen) &&
            engine.begin(gen,1,HostId(),config(),hub(2)) && started==1);
        if (!again) {
            wrongClass=true;
            assert(nxb::bringUp(rt,nub,hc)==3 && !registered);
            wrongClass=false;
        }
        assert(!nxb::bringUp(rt,nub,hc) && registered==1 && resetCount==1 && created==1 && started==2);
    }
    static uint32_t HostId(){return 0x112218d1;}
    void step(unsigned ms=4) {time+=ms;assert(engine.poll(time));}
    bool flush() {
        nxb::Work w{};
        if (!rt.box.ready(w)) return false;
        auto *wl=rt.owners[w.index].loop;
        assert(wl && !wl->runAction(nxb::Runtime::complete,wl,&rt,&w));
        return true;
    }
    void queue(Request &r) {assert(!hc->HC_IO_GATED(&r));}
    void sync(Request &r,IOReturn rc=0){
        queue(r);
        for (unsigned i=0;i<100 && !r.done;++i) {step();while(flush()){}}
        assert(r.done==1 && r.status==rc && !rt.box.count());
    }
    void ctl(Pipe *p,nxb::SetupPacket q) {Request r(hubDevice,p,q);sync(r);}
    void tree(Pipe *zero) {
        auto &x=host.hw;
        x.secondHub(2,12,true);
        ctl(zero,{0xa3,0,0,2,4});ctl(zero,{0x23,1,16,2,0});ctl(zero,{0x23,3,4,2,0});
        ctl(zero,{0xa3,0,0,2,4});ctl(zero,{0x23,1,20,2,0});
        auto *child=hc->HC_CREATE_DEVICE(2,nxb::Binding::Root|0x20000u,0);
        assert(child && child->addr==2 && created==3);
        auto *ctrl=openPipe(child,nullptr);
        auto tx=[&](nxb::SetupPacket q) {Request req(child,ctrl,q);sync(req);};
        tx({0,9,4,0,0});
        uint8_t flag[]{7,5,0x83,3,2,0,12};
        auto *status=openPipe(child,flag);
        Request irq(child,status,{},2);
        queue(irq);step();assert(!flush());
        x.attach(20,Keyboard,Low);x.keyboardLights(20);x.branchEvent(1u<<12);
        step();assert(flush() && !irq.status && irq.bytes==2 && irq.buf.data[1]==16);
        tx({0xa3,0,0,12,4});tx({0x23,1,16,12,0});tx({0x23,3,4,12,0});
        tx({0xa3,0,0,12,4});tx({0x23,1,20,12,0});
        const auto route=nxb::Binding::Root|0x2c000u;
        assert(!hc->HC_CREATE_DEVICE(0,12,0) && !hc->HC_CREATE_DEVICE(0,route^0x1000u,0));
        auto *kbd=hc->HC_CREATE_DEVICE(0,route,0);
        assert(kbd && kbd->addr==3 && created==4 && rt.stats.active==3);
        auto *setup=openPipe(kbd,nullptr);
        Request set(kbd,setup,{0,9,1,0,0});sync(set);
        uint8_t led[]{7,5,3,3,1,0,6};
        auto *lights=openPipe(kbd,led);
        Request badLED(kbd,lights,{},1);
        badLED.buf.data[0]=0x80;
        assert(hc->HC_IO_GATED(&badLED)==kIOReturnUnsupported && !rt.box.count());
        shortLed=true;
        assert(hc->HC_IO_GATED(&badLED)==kIOReturnBadArgument && !rt.box.count());
        shortLed=false;
        Request caps(kbd,lights,{},1);caps.buf.data[0]=2;
        sync(caps);
        assert(caps.bytes==1 && x.lastMask==2 && x.interruptLights==1 && caps.buf.data[0]==2);
        Request num(kbd,setup,{0x21,9,0x200,0,1});num.buf.data[0]=1;
        sync(num);
        assert(num.bytes==1 && x.lastMask==1 && x.controlLights==1 && num.buf.data[0]==1);
        Request feature(kbd,setup,{0x21,9,0x300,0,1});
        assert(hc->HC_IO_GATED(&feature)==kIOReturnUnsupported && !rt.box.count());
        assert(!hc->HC_CLOSE_PIPE_GATED(lights));lights->release();
        uint8_t e[]={7,5,0x81,3,8,0,10};
        auto *in=openPipe(kbd,e);
        Request key(kbd,in,{},8);
        queue(key);step();x.report(20,0x81,8,0,0,27);step();
        assert(flush() && key.bytes==8 && !key.status && key.buf.data[2]==27);
        Request pending(kbd,in,{},8);
        queue(pending);step();x.report(20,0x81,8,0,0,4);step();
        assert(!pending.done && rt.box.count()==1 && !hc->HC_DESTROY_DEVICE(child));
        assert(flush() && pending.status==kIOReturnNoDevice && !pending.bytes);
        assert(hc->HC_IO_GATED(&pending)==kIOReturnNoDevice);
        assert(!hc->HC_DESTROY_DEVICE(kbd) && rt.stats.active==1);
        x.unplug(2);
        ctl(zero,{0xa3,0,0,2,4});
        assert(!x.bridgeSlot && !engine.count());
        ctrl->release();status->release();setup->release();in->release();
        kbd->release();child->release();
    }
    void exercise() {
        assert(!hc->HC_CREATE_DEVICE(2,1,0));
        auto *zero=openPipe(hubDevice,nullptr);
        uint8_t status[]{7,5,0x81,3,2,0,12};
        auto *irq=openPipe(hubDevice,status);
        status[2]=0x01;openPipe(hubDevice,status,false);status[2]=0x81;
        status[4]=1;openPipe(hubDevice,status,false);status[4]=2;
        Request d(hubDevice,zero,{0x80,6,0x100,0,64});
        if (lastTicket.ticket) {
            queue(d);
            nxb::Work w{};
            step();assert(rt.box.ready(w) && w.ticket>lastTicket.ticket && lastTicket.index==w.index);
            assert(!loop.runAction(nxb::Runtime::complete,&loop,&rt,&lastTicket));
            assert(!d.done && !rt.box.cancel(lastTicket) && flush() && d.done==1 && !d.status);
        } else sync(d);
        assert(d.bytes==18 && d.buf.data[8]==0xd1);
        Request bad(hubDevice,zero,{0x80,6,0x300,0,64});sync(bad,kIOReturnUnsupported);
        assert(!bad.bytes && rt.stats.subclass==0x8006);
        Request write(hubDevice,zero,{0x21,9,0x200,0,1});
        assert(hc->HC_IO_GATED(&write)==kIOReturnUnsupported && !rt.box.count());
        Request over(hubDevice,zero,{0x80,6,0x100,0,18});
        over.buf.size=1;
        assert(hc->HC_IO_GATED(&over)==kIOReturnBadArgument && !over.done);
        ctl(zero,{0,9,1,0,0});
        Request change(hubDevice,irq,{},2);
        queue(change);
        assert(hc->HC_IO_GATED(&change)==kIOReturnBusy);
        step();assert(!flush());
        host.hw.attach(1,Keyboard,Low);host.hw.statusEvent(2);
        step();assert(flush() && change.status==0 && change.done==1 && change.bytes==1 && change.buf.data[0]==2);
        ctl(zero,{0xa3,0,0,1,4});ctl(zero,{0x23,1,16,1,0});ctl(zero,{0x23,3,4,1,0});
        assert(!hc->HC_CREATE_DEVICE(0,1,0));
        ctl(zero,{0xa3,0,0,1,4});ctl(zero,{0x23,1,20,1,0});
        assert(!hc->HC_CREATE_DEVICE(1,1,0) && !hc->HC_CREATE_DEVICE(0,2,0));
        auto *kid=hc->HC_CREATE_DEVICE(0,nxb::Binding::Root|0x10000u,0);
        assert(kid && kid->addr==2 && created==2 && !hc->HC_CREATE_DEVICE(0,1,0));
        auto *ctlPipe=earlyPipe;
        assert(ctlPipe && !rt.binding.earlyDevice() && !rt.creator);
        Request realDevice(kid,ctlPipe,{0x80,6,0x100,0,8});
        sync(realDevice);assert(realDevice.bytes==8 && realDevice.buf.data[1]==1);
        Request pick(kid,ctlPipe,{0,9,1,0,0});sync(pick);
        uint8_t desc[]{7,5,0x81,3,8,0,10};
        auto *in=openPipe(kid,desc);
        Request wrong(hubDevice,in,{},8);
        assert(hc->HC_IO_GATED(&wrong)==kIOReturnNoDevice);
        Request first(kid,in,{},8);
        queue(first);step();
        host.hw.report(1,0x81,8,0,0,5);step();
        nxb::Work ticket{};
        assert(rt.box.ready(ticket));
        assert(!hc->HC_ABORT_PIPE_GATED(in,0,nullptr));
        assert(flush() && first.status==kIOReturnAborted && !first.bytes && !first.buf.data[2]);
        Request next(kid,in,{},8);
        queue(next);
        assert(!loop.runAction(nxb::Runtime::complete,&loop,&rt,&ticket) && !next.done);
        step();host.hw.report(1,0x81,8,0,0,7);step();
        selfClosing=true;
        assert(flush() && next.bytes==8 && next.buf.data[2]==7 && !selfClosing && !next.status);
        assert(hc->HC_IO_GATED(&next)==kIOReturnNoDevice);
        in->release();
        in=openPipe(kid,desc);
        Request pending(kid,in,{},8);
        queue(pending);
        step();
        assert(!hc->HC_DESTROY_DEVICE(kid));
        assert(flush() && pending.status==kIOReturnNoDevice && pending.done==1 && !pending.bytes);
        host.hw.unplug(1);step(20);step(20);
        assert(!rt.box.find(2));
        assert(!hc->HC_CREATE_DEVICE(0,1,0));
        assert(ctlPipe->refs==1 && in->refs==1 && kid->refs==1);
        ctlPipe->release();in->release();kid->release();
        tree(zero);
        Request last(hubDevice,irq,{},2);
        queue(last);step();
        assert(!last.done && !flush() && host.hw.statusPending);
        engine.stop();assert(host.tx.finish());
        const auto gen=rt.stats.generation;
        nx_native_end(gen);
        assert(!nx_native_drained(gen) && !nx_native_reopen(gen,gen+1));
        assert(rt.box.ready(lastTicket));
        rt.drain();
        assert(last.done==1 && last.status==kIOReturnNoDevice && !rt.box.count() && !rt.draining);
        assert(rt.stats.posted==rt.stats.completed && woken && loop.refs==1);
        assert(!hc->HC_DESTROY_DEVICE(hubDevice) && !rt.stats.active);
        zero->release();irq->release();hubDevice->release();
        auto *oldPort=hc->rootPort;
        oldPort->retain();
        hc->stop(nub);
        assert(rt.objects==2 && !nx_native_drained(gen));
        nxb::retire(rt,nub,hc);
        assert(rt.objects==1 && rt.stats.phase==10 && !nx_native_drained(gen));
        assert(oldPort->PORT_GET_SPEED()==8 && oldPort->PORT_POWER_ON()==kIOReturnNoDevice);
        assert(!nx_native_reopen(gen,gen+2));
        oldPort->release();
        assert(!rt.objects && nx_native_drained(gen) && !nx_native_drained(gen+2));
        char out[768]{};
        assert(nx_native_text(out,sizeof out)>0 && strstr(out,"native=closed") &&
            strstr(out,"devices=4 ") && strstr(out,"input=0 ") && strstr(out,"keys=4 "));
    }
};

static void unavailableGate() {
    // The fake target has a pinned device and loop until the model
    // restores the gate explicitly. No completion outside the gate.
    nxb::Runtime r{};
    r.lock=&latch;
    r.prepare(99);
    IOService target{};target.gate=&loop;
    nxb::Route root{1,1,0,3,1,{{0x81,12,2},{}}};
    nxb::Route plan{};
    assert(r.box.publish(root) && r.binding.reserve(r.box,2,1,true,plan));
    assert(r.binding.bind(r.box,1,&target));
    Request req(&target,nullptr,{0x80,6,0x100,0,8});
    assert(!r.enqueue(&target,&req));
    r.shutdown(0);
    gateFailure=5;
    r.draining=true;r.drain();
    assert(gateFailure==1 && r.box.count()==1 && !req.done && r.closed &&
        !r.draining && r.stats.error==22 && loop.refs==2 && target.refs==2);
    // Test-only release once the simulated work loop responds again.
    r.draining=true;r.drain();
    assert(!gateFailure && !r.box.count() && req.done==1 && !req.bytes &&
        req.status==kIOReturnNoDevice && !r.draining && loop.refs==1 && target.refs==1);
}
static void provisionalRollback() {
    nxb::Route root{1,1,0,3,1,{{0x81,12,2},{}}};
    for (unsigned i=0;i<4;++i) {
        nxb::Binding b{};
        nxb::Mailbox m{};
        nxb::Route plan{};
        IOService obj{},other{};
        assert(m.publish(root) && b.reserve(m,2,1,true,plan));
        assert(b.early(m,&obj,1,nullptr) && b.open(m,&obj,&other,1,0));
        if (i==0) m.stop();
        if (i==1) assert(b.disable(&obj));
        assert(!b.bind(m,1,i==2?nullptr:i==3?&other:&obj));
        assert(!b.earlyDevice() && !b.device(&obj) && !b.root() && !b.close(&other));
        if (i) assert(b.reserve(m,2,1,true,plan) && b.bind(m,1,&other));
    }
}
int main() {
    unavailableGate();provisionalRollback();
    char out[768]{};
    assert(!nx_native_open(1) && nx_native_text(out,sizeof out)>0 && strstr(out,"native=idle"));
    auto *service=nx_native_open(Model::generation);
    assert(service && service->portal.available() && !nx_native_open(Model::generation));
    auto *rt=nxb::current();
    assert(rt && !rt->online() && !registered);
    for (unsigned i=0;i<3;++i) {
        started=created=resetCount=0;
        const unsigned generation=unsigned(Model::generation)+i*2;
        assert(rt->stats.generation==generation && rt->stats.phase==1 && !rt->stats.posted);
        ModelKit kit(*rt);
        nx_native_end(generation-2);
        assert(!nx_native_drained(generation) && !nx_native_reopen(generation,generation+2));
        kit.exercise();
        assert(!memory && registered==1 && classLoads==4 && nx_native_drained(generation));
        assert(!nx_native_reopen(generation,generation) && !nx_native_reopen(generation-2,generation+2));
        assert(!nx_native_reopen(generation,0x80000000u) && !nx_native_open(generation+2));
        rt->stats.error=22;
        assert(!nx_native_reopen(generation,generation+2));
        rt->stats.error=0;
        if (i<2) assert(nx_native_reopen(generation,generation+2)==service && !nx_native_drained(generation));
    }
    return 0;
}
