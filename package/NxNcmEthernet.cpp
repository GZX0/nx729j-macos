// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB cable, local addresses only. This class is registered on demand,
// after the host selects the real CDC-NCM data alternate. It never
// publishes Wi-Fi overrides, installs a filter on en0 or configures IP.
#include <IOKit/IOLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/OSKextLib.h>
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include <sys/systm.h>
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#endif
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#include "NxNcmKernel.h"

static_assert(sizeof(IOEthernetController)==SHENG_ETHERNET_CONTROLLER_SIZE);
static_assert(sizeof(IOEthernetInterface)==SHENG_ETHERNET_INTERFACE_SIZE);
extern kmod_info_t g_kernel_kmod_info;
extern "C" void nx_usb_net_init() __asm__("__GLOBAL__sub_I_NxNcmEthernet.cpp");
extern "C" volatile int sheng_ethernet_state;
extern "C" ifnet_t sheng_ethernet_ifnet();

namespace wired=nx_usb::ncm;
class NxNcmEthernet: public IOEthernetController {
    OSDeclareDefaultStructors(NxNcmEthernet)
    IOLock *lifecycle=nullptr;
    IOEthernetInterface *port=nullptr;
    const IONetworkMedium *medium=nullptr;
    uint32_t advertised=0;
    bool update(unsigned bps) {
        if (advertised==bps) return true;
        if (!setLinkStatus(bps?kIONetworkLinkValid|kIONetworkLinkActive:kIONetworkLinkValid,
                           bps?medium:nullptr,bps)) return false;
        advertised=bps;
        return true;
    }
public:
    wired::Channel *channel=nullptr;
    UInt32 getFeatures() const override {return kIONetworkFeatureNoBSDWait;}
    IOReturn getHardwareAddress(IOEthernetAddress *out) override {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes,wired::Device,6);
        return kIOReturnSuccess;
    }
    IOReturn getChecksumSupport(UInt32 *mask,UInt32,bool) override {
        if (mask) *mask=0;
        return mask?kIOReturnUnsupported:kIOReturnBadArgument;
    }
    IOReturn enable(IONetworkInterface *) override {
        return channel && channel->enable(true)?kIOReturnSuccess:kIOReturnNoDevice;
    }
    IOReturn disable(IONetworkInterface *) override {
        if (channel) channel->enable(false);
        return kIOReturnSuccess;
    }
    IOReturn setMulticastMode(bool) override {return kIOReturnSuccess;}
    IOReturn setMulticastList(IOEthernetAddress *,UInt32) override {return kIOReturnSuccess;}
    IOReturn setPromiscuousMode(bool on) override {return on?kIOReturnUnsupported:kIOReturnSuccess;}
    // Direct path, no IOOutputQueue. Consume the chain even on pressure.
    UInt32 outputPacket(mbuf_t packet,void *) override {
        if (!packet) return EINVAL;
        const auto id=channel?channel->current():0;
        const size_t length=mbuf_pkthdr_len(packet);
        UInt32 rc=ENXIO;
        if (id) {
            uint8_t bytes[wired::FrameSize];
            rc=EINVAL;
            if (length>=14 && length<=sizeof bytes && !mbuf_copydata(packet,0,length,bytes)) {
                unsigned n=unsigned(length);
                while (n<60) bytes[n++]=0;
                rc=channel->output(id,bytes,n)?0:ENOBUFS;
            }
        }
        freePacket(packet);
        return rc;
    }
    bool start(IOService *parent) override {
        if (!channel || channel->view().ended || lifecycle || !(lifecycle=IOLockAlloc()) ||
            !IOEthernetController::start(parent)) return false;
        auto *media=OSDictionary::withCapacity(1);
        auto *entry=IONetworkMedium::medium(IOMediumType(kIOMediumEthernetAuto),480000000ULL);
        if (media && entry && IONetworkMedium::addMedium(media,entry) && publishMediumDictionary(media))
            medium=IONetworkMedium::getMediumWithType(getMediumDictionary(),entry->getType());
        if (entry) entry->release();
        if (media) media->release();
        if (!medium || !setSelectedMedium(medium) || !setLinkStatus(kIONetworkLinkValid,nullptr))
            return false;
        auto *mac=OSData::withBytes(wired::Device,6);
        if (!mac) return false;
        const bool tagged=setProperty("IOMACAddress",mac);
        mac->release();
        if (!tagged) return false;
        setProperty("IOBuiltin",false);
        setProperty("NX729JUSBNetwork",true);
        if (channel->view().ended ||
            !attachInterface(reinterpret_cast<IONetworkInterface **>(&port),false)) return false;
        port->setProperty("IOBuiltin",false);
        port->setProperty("IOPrimaryInterface",false);
        port->registerService();
        return true;
    }
    void stop(IOService *parent) override {
        if (channel) channel->shutdown(14);
        if (lifecycle) {
            IOLockLock(lifecycle);
            auto *old=port;
            port=nullptr;
            IOLockUnlock(lifecycle);
            if (old) {detachInterface(old);old->release();}
        }
        IOEthernetController::stop(parent);
    }
    void free() override {
        if (lifecycle) {IOLockFree(lifecycle);lifecycle=nullptr;}
        IOEthernetController::free();
    }
    // One delivery thread, one retained interface for its entire run.
    // The channel outlives any outstanding network callback. Recheck the
    // epoch after mbuf allocation and never hold the channel lock in BSD.
    unsigned deliver(wired::Wake &wake) {
        if (!lifecycle) return 6;
        IOLockLock(lifecycle);
        IOEthernetInterface *iface=port;
        if (iface) iface->retain();
        IOLockUnlock(lifecycle);
        if (!iface) return 6;
        unsigned error=0,waits=0;
        wired::Packet packet{};
        for (;;) {
            const unsigned stamp=wake.stamp();
            const auto state=channel->view();
            if (state.ended) break;
            auto *ifp=iface->getIfnet();
            const char *name=ifp?ifnet_name(ifp):nullptr;
            if (!ifp || !name) {
                if (state.ready || ++waits>200) {error=7;break;}
                wake.pause(stamp,50);continue;
            }
            const unsigned unit=ifnet_unit(ifp);
            if (name[0]!='e' || name[1]!='n' || name[2] || !unit ||
                ifp==sheng_ethernet_ifnet() || (state.ready && state.unit!=unit)) {error=8;break;}
            if (!state.ready) {
                if (!channel->attach(unit)) {error=9;break;}
                continue;
            }
            if (!update(state.active()?state.bps:0)) {error=10;break;}
            if (!state.active() || !channel->input(packet)) {
                wake.pause(stamp,100);continue;
            }
            auto *m=allocatePacket(packet.size);
            if (!m) {channel->submitted(packet.epoch,false);continue;}
            if (mbuf_copyback(m,0,packet.size,packet.bytes,MBUF_DONTWAIT)!=0 ||
                channel->current()!=packet.epoch) {
                freePacket(m);channel->submitted(packet.epoch,false);continue;
            }
            const auto sent=iface->inputPacket(m,packet.size);
            channel->submitted(packet.epoch,sent!=0);
        }
        update(0);
        iface->release();
        return error;
    }
};
OSDefineMetaClassAndStructors(NxNcmEthernet, IOEthernetController)

namespace nx_usb::ncm {
struct WiredStart {
    Channel *channel;
    Wake *wake;
};
static WiredStart job{};
static unsigned used;
extern "C" bool nx_ncm_available() {
    if (sheng_ethernet_state!=1) return false;
    auto *p=sheng_ethernet_ifnet();
    if (!p || ifnet_unit(p)!=0) return false;
    const auto *n=ifnet_name(p);
    return n && n[0]=='e' && n[1]=='n' && !n[2];
}
static unsigned startNetwork(WiredStart &w) {
    if (!nx_ncm_available() || !w.channel->lineOpen()) return 1;
    auto *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return 2;
    nx_usb_net_init();
    if (OSMetaClass::postModLoad(handle)) return 3;
    auto *parent=IOService::getResourceService();
    if (!parent || w.channel->view().ended) return 4;
    auto *net=OSTypeAlloc(NxNcmEthernet);
    if (!net) return 4;
    net->channel=w.channel;
    unsigned result=4;
    if (net->init(nullptr) && net->attach(parent)) {
        if (!net->start(parent)) {net->detach(parent);result=5;}
        else {
            net->registerService();
            result=net->deliver(*w.wake);
            w.channel->shutdown(result);
            net->terminate();
        }
    }
    net->release();
    return result;
}
static void service(void *p,wait_result_t) {
    auto &w=*static_cast<WiredStart *>(p);
    w.channel->shutdown(startNetwork(w));
    thread_terminate(current_thread());
}
extern "C" bool nx_ncm_attach(Channel *ch,Wake *w) {
    if (!ch || !w || !w->lock || !ch->lineOpen() || !nx_ncm_available() ||
        __atomic_exchange_n(&used,1u,__ATOMIC_ACQ_REL)) return false;
    job={ch,w};
    thread_t t=nullptr;
    if (kernel_thread_start(service,&job,&t)!=KERN_SUCCESS) return false;
    thread_deallocate(t);
    return true;
}
} // namespace nx_usb::ncm
