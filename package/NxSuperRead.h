// SPDX-License-Identifier: BSD-2-Clause-Patent
// Restricted SuperSpeed test. Reuse the running Probe after the root
// hub's BOS status stage. No companion port, streams, storage driver,
// arbitrary requests or outlet power. Do not publish raw media data.
#pragma once
#include "NxBulkOnly.h"
#include "NxXhci.h"

namespace nx_usb::xhci::ssread {
// The extra eight pages are in the same already isolated 32-page window.
// Slot 2 owns a separate EP0 and two non-streaming bulk rings.
constexpr unsigned context=0x18000,ep0=0x18800,in=0x19000,out=0x1a000;
constexpr unsigned cbw=0x1b000,csw=0x1b040,bounce=0x1c000;
static_assert(scratch+17*4096==context && context+32*64==ep0 &&
              ep0+128*16==in && in+4096==out && out+4096==cbw &&
              cbw+bot::Cbw::bytes<=csw && csw+13<=bounce &&
              bounce+media::burst*media::sector==dma::kBytes &&
              (iova(bounce)&65535)==0xc000, "USB3 slot layout");
static_assert(bot::Cbw::maxCommands*2+1<ringSize, "bulk ring cannot wrap");

struct Rates {
    unsigned gen1=0,gen2=0;
    // Call only after HubBos::parse validates paired symmetric attributes.
    // Speeds in the hub's extended status name its own local speed IDs.
    bool collect(const uint8_t *p,unsigned n) {
        gen1=gen2=0;
        for (unsigned i=5;i<n;) {
            if (n-i<3 || p[i]<3 || p[i]>n-i) return false;
            const auto stop=i+p[i];
            if (p[i+2]==10) {
                if (p[i]<20 || (p[i]&3) || p[i+9]!=0x11) return false;
                for (unsigned j=i+12;j<stop;j+=4) {
                    const unsigned protocol=p[j+1]>>6, exp=(p[j]>>4)&3, rate=media::le16(p+j+2);
                    const auto bit=1u<<(p[j]&15);
                    if (protocol==1 && ((exp==3 && rate==10) || (exp==2 && rate==10000))) gen2|=bit;
                    if (!protocol && ((exp==3 && rate==5) || (exp==2 && rate==5000))) gen1|=bit;
                }
                return gen2 && !(gen1&gen2);
            }
            i=stop;
        }
        return true;
    }
    unsigned speed(unsigned parent,uint32_t extended) const {
        if (parent==4) return !extended?4:0;
        // RX and TX lane counts are zero based. Only x1 and a single
        // symmetric speed ID are accepted. Never infer 10G from the hub.
        if (parent!=5 || (extended&~255u) || (extended&15)!=(extended>>4)) return 0;
        const auto bit=1u<<(extended&15);
        return (gen1&bit)?4:(gen2&bit)?5:0;
    }
};
enum Stage : unsigned { None, Root, Depth, Detect, Reset, Child, Descriptor, Configure,
                        Bulk, Release, Detached };
struct Trace {
    Rates rates{};
    bot::Trace scsi{};
    Stage stage=None;
    unsigned port=0,mbps=0,code=0;
    bool done() const {return stage==Detached && mbps && port && scsi.verified();}
};

// All doorbells, including clears and shutdown commands, remain subject
// to the original private SID, PD, USB-only route, PIPE and time budget.
// No command is retried after a failed completion or revocation.
template<class Bus> class Transport {
    Bus &bus;
    Area mem;
    const Caps &c;
    const unsigned root,upstream;
    Trace &r;
    const HubConfig &cfg;
    HubDetails &hub;
    unsigned hubAddr=0,devAddr=0,child=0,tag=0;
    unsigned cmd=commands+3*16,first=control+5*48,second=ep0;
    unsigned rx=in,tx=out;
    bot::Config device{};
    bool fault=false,selected=false,configured=false;
    bool stop() {fault=true;return false;}
    bool live() {return (!fault && bus.live()) || stop();}
    void clear(unsigned off,unsigned n) {
        for (unsigned i=0;i<n;++i) mem.p[off+i]=0;
    }
    bool ring(unsigned p,unsigned slot,unsigned target,unsigned tail=0) {
        if (!live() || !bus.ring(p,slot,target,tail)) return stop();
        bus.fence();
        return live();
    }
    bool command(unsigned type,unsigned slot,bool release=false) {
        if (!live() || cmd>=commands+16*12 || (slot!=1 && slot!=2)) return stop();
        const auto off=cmd;
        cmd+=16;
        const bool enable=type==9, remove=type==10;
        if (!enable && !remove && type!=11 && type!=12) return stop();
        if ((enable && slot!=2) || (release && type!=12)) return stop();
        const auto payload=enable || remove || release ? 0u:iova(inCtx);
        const auto arg=enable ? c.ssSlot<<16 : (slot<<24)|(release?1u<<9:0);
        mem.trb(off,payload,0,0,(type<<10)|arg);
        return ring(off,slot,0);
    }
    // Keep EP0 transfers on the exact cursor produced by the preceding
    // status stage. There is no Link TRB traversal within this bounded run.
    bool controlTd(unsigned slot,uint32_t setup,unsigned index,unsigned n,uint8_t *copy=nullptr) {
        auto &next=slot==1?first:second;
        if (!live() || (slot!=1 && slot!=2) || index>15 || n>HubBos::maxBytes ||
            (bool(setup&128)!=bool(n)) || (copy && !n) ||
            next+48>(slot==1?control+16*255:ep0+16*127)) return stop();
        clear(buffer,HubBos::maxBytes);
        const auto p=next,tail=n?32u:16u;
        next+=tail+16;
        mem.trb(p,setup,index|(n<<16),8,(2u<<10)|64|(n?3u<<16:0));
        if (n) mem.trb(p+16,iova(buffer),0,n,(3u<<10)|(1u<<16)|5);
        mem.trb(p+tail,0,0,0,(4u<<10)|33|(n?0:1u<<16));
        if (!ring(p,slot,1,tail)) return false;
        if (copy) for (unsigned j=0;j<n;++j) copy[j]=mem.p[buffer+j];
        return live();
    }
    bool configIs(unsigned slot,unsigned value) {
        return controlTd(slot,0x880,0,1) && mem.p[buffer]==value;
    }
    bool powerIsGood() {
        // Device Status: self powered, no undefined or test bits.
        return controlTd(1,0x80,0,2) && (mem.get(buffer)&0xffe1)==1;
    }
    bool healthy() {
        return controlTd(1,0xa0,0,4) && !mem.get(buffer);
    }
    void input(unsigned mask) {
        clear(inCtx,c.stride*33);
        mem.put(inCtx+4,mask);
    }
    bool attachHub() {
        r.stage=Root;
        if (!live() || !cfg.selfPowered || cfg.maxMa>500 || cfg.protocol!=3 ||
            !configIs(1,0) || !powerIsGood()) return false;
        hubAddr=mem.get(outCtx+12)&255;
        if (!mem.interrupt(c,root,upstream,cfg) || !command(12,1) ||
            !mem.configured(c,root,upstream,cfg,hubAddr)) return false;
        selected=true;
        if (!controlTd(1,0x900|(cfg.number<<16),0,0) ||
            !configIs(1,cfg.number) || !powerIsGood()) return false;
        r.stage=Depth;
        uint8_t desc[12]{};
        if (!controlTd(1,0x2a0006a0,0,12,desc) ||
            !HubDetails::parse(desc,sizeof desc,upstream,cfg,hub) || hub.ports>8 ||
            hub.compound || hub.fixed || hub.protection==HubDetails::Control::Absent ||
            hub.powerGoodMs>200 || !healthy()) return false;
        // SET_HUB_DEPTH(0) for the only hub, directly on the xHC root.
        if (!controlTd(1,0x0c20,0,0)) return false;
        const auto header=(Area::dci(cfg)<<27)|(1u<<26)|(upstream<<20);
        const auto ports=(hub.ports<<24)|(root<<16);
        input(1);
        mem.put(inCtx+c.stride,header);
        mem.put(inCtx+c.stride+4,ports);
        if (!command(12,1) || mem.get(outCtx)!=header || (mem.get(outCtx+4)&0xffff0000u)!=ports ||
            !mem.configured(c,root,upstream,cfg,hubAddr)) return false;
        return bus.wait(hub.powerGoodMs) && live();
    }
    bool readPort(unsigned port,uint32_t &raw,unsigned &rate) {
        const bool ext=upstream==5;
        if (!port || port>hub.ports || !controlTd(1,ext?0x200a3u:0xa3u,port,ext?8:4)) return false;
        raw=mem.get(buffer);
        rate=0;
        if (hub.port(port,upstream,raw)!=HubDetails::State::Ok) return false;
        if ((raw&0xffff)==0x203)
            rate=r.rates.speed(upstream,ext?mem.get(buffer+4):0);
        return true;
    }
    bool marked(unsigned port,unsigned change) {
        if (!port || port!=r.port || !(change==16 || change==20)) return false;
        return controlTd(1,0x123|(change<<16),port,0);
    }
    bool samePort() {
        uint32_t raw=0;
        unsigned speed=0;
        return live() && child && readPort(r.port,raw,speed) && raw==0x203 && speed==child;
    }
    bool detect() {
        r.stage=Detect;
        uint32_t history[8]{};
        if (!healthy()) return false;
        for (unsigned pass=0;pass<2;++pass) {
            for (unsigned i=0;i<hub.ports;++i) {
                unsigned port=pass?hub.ports-i:i+1;
                uint32_t raw=0;
                unsigned speed=0;
                if (!readPort(port,raw,speed)) return false;
                if (pass && history[port-1]!=raw) return false;
                history[port-1]=raw;
                if (!(raw&1)) {
                    if (raw&0xfffffc1fu) return false;
                    continue;
                }
                // A default-state child must be the sole removable USB3
                // device. Never reset a hub with other connected ports.
                if (!speed || !(c.speeds&(1u<<speed)) || (raw&~0x110000u)!=0x203 ||
                    (r.port && (port!=r.port || speed!=child))) return false;
                r.port=port;child=speed;
            }
            if (!r.port || !healthy() || (!pass && !bus.wait(100))) return false;
        }
        const auto latch=history[r.port-1];
        if (((latch&0x10000) && !marked(r.port,16)) ||
            ((latch&0x100000) && !marked(r.port,20)) || !samePort()) return false;
        r.stage=Reset;
        // One downstream PORT_RESET. No BH_PORT_RESET, root reset or
        // PORT_POWER. A new C_CONNECTION is never acknowledged here.
        if (!controlTd(1,0x40323,r.port,0)) return false;
        for (unsigned i=0;i<6;++i) {
            uint32_t raw=0;
            unsigned speed=0;
            if (!bus.wait(10) || !readPort(r.port,raw,speed) ||
                (raw&0xffef0201u)!=0x201u) return false;
            if (raw&16) continue;
            if (raw!=0x100203u || speed!=child || !marked(r.port,20) ||
                !bus.wait(10) || !samePort() || !healthy()) return false;
            r.mbps=xhci::mbps(child);
            return r.mbps!=0;
        }
        return false;
    }
    uint32_t slot(unsigned entries) const {
        return (entries<<27)|(child<<20)|r.port;
    }
    bool addressed(unsigned state,unsigned entries) {
        return devAddr && devAddr<=127 && devAddr!=hubAddr &&
            mem.get(context)==slot(entries) && (mem.get(context+4)&0xffff0000u)==(root<<16) &&
            (mem.get(context+12)&0xf80000ffu)==((state<<27)|devAddr) &&
            (mem.get(context+c.stride)&7)==1;
    }
    bool address() {
        r.stage=Child;
        if (!live() || mem.get(dcbaa+16) || mem.get(dcbaa+20) || !command(9,2)) return false;
        clear(context,dma::kBytes-context);
        mem.put(dcbaa+16,iova(context));
        mem.trb(ep0+16*127,iova(ep0),0,0,(6u<<10)|3);
        input(3);
        mem.put(inCtx+c.stride,slot(1));
        mem.put(inCtx+c.stride+4,root<<16);
        const auto ep=inCtx+2*c.stride;
        mem.put(ep+4,(512u<<16)|(4u<<3)|(3u<<1));
        mem.put(ep+8,iova(ep0)|1);
        mem.put(ep+16,8);
        if (!command(11,2)) return false;
        devAddr=mem.get(context+12)&255;
        return addressed(2,1) && bus.wait(2) && samePort();
    }
    bool identify() {
        r.stage=Descriptor;
        uint8_t dev[18]{},head[9]{},body[bot::Config::bytes]{};
        if (!controlTd(2,0x01000680,0,sizeof dev,dev) || !bot::Config::device(dev,child) ||
            !controlTd(2,0x02000680,0,sizeof head,head) || !bot::Config::header(head) ||
            !controlTd(2,0x02000680,0,sizeof body,body) ||
            !bot::Config::parse(head,body,device)) return false;
        uint8_t bos[5]{},caps[HubBos::maxBytes]{};
        if (!controlTd(2,0x0f000680,0,sizeof bos,bos)) return false;
        const auto bytes=HubBos::size(bos);
        const bool valid=bytes && controlTd(2,0x0f000680,0,bytes,caps) &&
            HubBos::parse(bos,caps,bytes,child);
        auto *wipe=static_cast<volatile uint8_t *>(caps);
        for (unsigned i=0;i<sizeof caps;++i) wipe[i]=0;
        return valid && configIs(2,0) && samePort();
    }
    static unsigned kind(const bot::Bulk &b) {
        return (1024u<<16)|(b.burst<<8)|(((b.target&1)?6u:2u)<<3)|(3u<<1);
    }
    void endpoint(const bot::Bulk &b,unsigned ringBase) {
        const auto ep=inCtx+c.stride*(b.target+1);
        mem.put(ep+4,kind(b));
        mem.put(ep+8,iova(ringBase)|1);
        mem.put(ep+16,1024);
        mem.trb(ringBase+16*255,iova(ringBase),0,0,(6u<<10)|3);
    }
    bool configuredPipe(const bot::Bulk &b,unsigned ringBase) {
        const auto ep=context+c.stride*b.target;
        return mem.get(ep)==1 && (mem.get(ep+4)&0xffffff38)==(kind(b)&0xffffff38) &&
            mem.get(ep+8)==(iova(ringBase)|1) && !mem.get(ep+12);
    }
    bool configure() {
        r.stage=Configure;
        if (!live() || !powerIsGood() || !healthy() || !addressed(2,1)) return false;
        const auto &a=device.in,&b=device.out;
        const auto last=a.target>b.target?a.target:b.target;
        input(1u|(1u<<a.target)|(1u<<b.target));
        mem.put(inCtx+c.stride,slot(last));
        mem.put(inCtx+c.stride+4,root<<16);
        endpoint(a,in); endpoint(b,out);
        if (!command(12,2) || !addressed(3,last) ||
            !configuredPipe(a,in) || !configuredPipe(b,out) || !samePort()) return false;
        configured=true;
        if (!controlTd(2,0x900|(device.number<<16),0,0) ||
            !configIs(2,device.number) || !samePort() || !powerIsGood()) return false;
        return true;
    }
    bool normal(bool input,unsigned data,unsigned n) {
        unsigned &cursor=input?rx:tx;
        if (!live() || !configured || r.stage!=Bulk ||
            cursor>=(input?in:out)+16*255 || !n ||
            (input ? ((data!=csw || n!=13) && (data!=bounce || n>media::burst*media::sector)) :
                     (data!=cbw || n!=bot::Cbw::bytes))) return stop();
        const auto off=cursor;
        cursor+=16;
        // One complete TD per stage. IOC always, ISP for IN to ensure
        // that a short read is reported and rejected before another CBW.
        mem.trb(off,iova(data),0,n,(1u<<10)|32|(input?4u:0u));
        return ring(off,2,input?device.in.target:device.out.target);
    }
    friend class bot::Session<Transport>;
    bool settle() {return live() && bus.wait(10) && samePort();}
    bot::Reply exchange(const bot::Cbw &packet) {
        if (!live() || !configured || r.stage!=Bulk || !packet.valid(tag+1) ||
            !samePort() || (tag%6==0 && (!healthy() || !powerIsGood()))) return {};
        ++tag;
        const auto n=packet.size();
        clear(cbw,64);clear(csw,64);clear(bounce,media::sector*media::burst);
        for (unsigned i=0;i<sizeof packet.p;++i) mem.p[cbw+i]=packet.p[i];
        if (!normal(false,cbw,sizeof packet.p) ||
            (n && !normal(true,bounce,n)) || !normal(true,csw,13) || !live()) return {};
        return {mem.p+bounce,mem.p+csw};
    }
    bool detach() {
        if (!live() || !command(10,2)) return false;
        configured=false;
        mem.put(dcbaa+16,0);
        if (!samePort() || !healthy() || !configIs(1,cfg.number) ||
            !controlTd(1,0x900,0,0) || !configIs(1,0) ||
            !command(12,1,true) || !mem.addressed(c,root,upstream) || (mem.get(outCtx+12)&255)!=hubAddr ||
            (mem.get(outCtx+Area::dci(cfg)*c.stride)&7) || !command(10,1)) return false;
        selected=false;
        return live();
    }
    bool release() {
        r.stage=Release;
        if (!live() || !samePort() || !healthy() || !powerIsGood() || !configured ||
            !configIs(2,device.number) || !controlTd(2,0x900,0,0) || !configIs(2,0) ||
            !command(12,2,true) || !addressed(2,1) ||
            (mem.get(context+device.in.target*c.stride)&7) ||
            (mem.get(context+device.out.target*c.stride)&7) || !detach()) return false;
        r.stage=Detached;
        return live();
    }
public:
    Transport(Bus &wire,Area area,const Caps &caps,unsigned port,unsigned speed,Trace &log,
              const HubConfig &config,HubDetails &details):
        bus(wire),mem(area),c(caps),root(port),upstream(speed),r(log),cfg(config),hub(details) {}
    Transport(const Transport &)=delete;
    bool unresolved() const {return selected || configured;}
    bool run() {
        if (r.stage!=None || !mem.p || c.pads>17 || (c.stride!=32 && c.stride!=64) ||
            !root || root!=c.usb3 || (upstream!=4 && upstream!=5) ||
            !(c.speeds&(1u<<upstream)) || !live() || !attachHub() || !detect() ||
            !address()) return false;
        if (!identify()) {
            // The peripheral was never configured. A complete but
            // unsupported descriptor can be rejected without leaving
            // a live slot. Never follow a transport error with commands.
            if (live() && addressed(2,1) && samePort() && healthy() && powerIsGood())
                (void)detach();
            return false;
        }
        if (!configure()) return false;
        r.stage=Bulk;
        const bool matched=bot::Session<Transport>(*this,r.scsi).run();
        // Only deconfigure a device after every transaction completed
        // with a matching CSW. Malformed media can be cleanly released.
        if (fault || !live() || r.scsi.commands!=r.scsi.answers || !tag) return false;
        return release() && matched && r.done();
    }
};
} // namespace nx_usb::xhci::ssread
