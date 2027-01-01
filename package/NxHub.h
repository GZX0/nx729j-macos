// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single-use, polled USB2 or USB3 hub check. The default probe stops at
// Addressed. An opt-in, externally powered test fixture can additionally
// configure a hub and read its class descriptor. A separate USB2 HID
// transaction uses only ports that are already powered.
// This object is intentionally independent of the gadget and AppleUSBXHCI.
#pragma once
#include "NxXhci.h"
#include "NxSuperRead.h"
#include "NxHostPath.h"
#include "NxPipe.h"
#include "NxHidTransfer.h"
#include "NxOtgContact.h"
#include "NxDisplayUsb.h"
#include "NxDeskInput.h"
#include "NxNativeHost.h"

namespace nx_usb::xhci {
enum class Wiring { Routed, UtmiOnly, InheritedPipe };
template<class Platform, class Mapper, class Mapping=dma::Stream<Mapper>> class BoardHost;
enum class Result {
    Refused, Geometry, Busy, Access, Changed, Timeout, Controller, Port, Overcurrent,
    Speed, Completion, Unexpected, Address, Descriptor, OtherDevice, Hub, Retain,
    Power, Configuration, Class, PortChanged, Capability, DirectInput, Marker
};
enum class Step { Lease, Capabilities, Stopped, Setup, Start, Port, Test, Enable, Address, Read,
                  ConfigHeader, ConfigBody, Disable, Budget, Configure, Select, HubHeader,
                  HubBody, HubStatus, PortStatus, Release, Deconfigure, BosHeader, BosBody,
                  HubContext, Input, Storage };
// Opt-in only. check() is a live platform grant, never inferred from VID/PID,
// a USB descriptor, a PD contract or a read of VBUS. It must also cover the
// possibility that a hub switches on its sockets automatically on configuration.
// The owner must have verified the external supply, protection, current budget
// and a physically empty test fixture before granting it. Revoke atomically
// with the controller lease, with an independent hard deadline for the grant.
struct HubGrant {
    const void *owner=nullptr;
    uint32_t identity=0; // low 16 bits VID, high 16 bits PID
    unsigned maxMa=0;
    bool (*check)(const void *,const nx_qmp::Route &,Link,uint32_t,unsigned)=nullptr;
};
// Cached non-identifying evidence only. The reader never touches MMIO,
// descriptors, DMA addresses, USB strings or keyboard/mouse payloads.
struct InputTrace {
    unsigned portsc=0,code=0,ports=0,powered=0,connected=0,enabled=0,changed=0;
    unsigned controllerMa=0,budgetMa=0,powerGoodMs=0;
    unsigned secondary=0,behind=0,wheels=0;
    uint32_t issued=0,raised=0;
};
struct Report {
    Result result=Result::Refused;
    Step step=Step::Lease;
    bool touched=false, halted=false;
    unsigned completions=0, linkMbps=0, companionMbps=0;
    unsigned directKbps=0, directConfig=0;
    HubConfig config{};
    HubDetails details{};
    bool configurationUnresolved=false;
    unsigned inputs=0, inputError=0;
    unsigned keyboardReports=0, mouseReports=0;
    InputTrace trace{};
    ssread::Trace media{};
};

// owned(window,plan) checks the SAME controller, SID, ASID, active SMMU
// context and dedicated coherent pages for this entire lease. It excludes
// gadget, AppleUSBXHCI, competing host users, PHY gating and automatic
// suspend. The controller must enter freshly reset, halted, in host mode.
// current(route,link) revalidates the live UCSI insertion, port route, PHY,
// voltage and independent physical power grant. USB3 additionally requires
// QMP+PIPE and USB lane ownership. Loss revokes all operations
// except stopping our own controller. No callback may sleep under an MMIO
// spinlock. The platform must serialize revocation with load32/store32.
// fence() supplies ordered DMA/MMIO barriers. All allocations remain pinned
// until separate SMMU teardown, including on success. Retain is irreversible.
template<class Bus>
class Probe {
    template<class, class, class> friend class BoardHost;
    Bus &io;
    dma::Window w;
    dma::Config plan;
    nx_qmp::Route route;
    nx_qmp::Contact contact;
    Link link;
    Area mem;
    Caps caps{};
    Report r{};
    bool used=false, running=false, ready=false;
    unsigned next=0, cmd=0, root=0, speed=0;
    HubGrant grant{};
    unsigned cursor=Area::setup(3), requestedMa=0;
    bool granted=false;
    bool storage=false;
    void *inputOwner=nullptr;
    bool (*inputRun)(Probe &,void *,HubConfig,uint32_t)=nullptr;
    // Only BoardHost may supply a separate, live D+/D- grant. No fallback
    // to it on a lost QMP lease, no configuration of the external hub.
    bool (*highSpeed)(Bus &)=nullptr;
    int (*keepInput)(Bus &,unsigned,unsigned,unsigned)=nullptr;
    nx_dock::Service *desktop=nullptr;
    native::Service *systemBus=nullptr;
    // No synthetic PAN for an ordinary USB-only connector. The board
    // explicitly checks warm COM, PCS, PIPE and the physical orientation.
    bool inheritedPipe=false,pipeGrant=false;
    // An explicit dual probe keeps the SS lease for its whole lifetime.
    // Only after BOS and Disable Slot may we touch the matching HS port.
    unsigned retainedSpeed=0;
    bool companionStable() {
        if (!retainedSpeed || !running) return true;
        uint32_t v=0;
        return root==caps.usb2 && caps.usb3 && pipeGrant && link==Link::Usb3 &&
               io.load32(caps.port(caps.usb3),v) &&
               (v&0x80fe3fffu)==(0x203u|(retainedSpeed<<10));
    }
    unsigned maxUsb3Mbps=10000;
    bool privateVm=false, directAllowed=false,switches=false;
    using Query=Area::Query;

    bool fail(Result why) { r.result=why; return false; }
    bool owned() { return io.owned(w,plan); }
    bool current() { return highSpeed ? highSpeed(io) : io.current(route,link); }
    bool live() {
        return (owned() && current() && companionStable() && (!granted ||
                grant.check(grant.owner,route,link,grant.identity,requestedMa)) && owned()) ||
               fail(Result::Changed);
    }
    bool get(unsigned reg, uint32_t &word) {
        if (!live()) return false;
        if (!region(reg,4) || !io.load32(reg,word) || word==UINT32_MAX) return fail(Result::Access);
        if (inputRun && root && reg==caps.port(root)) r.trace.portsc=word;
        return live();
    }
    bool set(unsigned reg, uint32_t word) {
        if (!live()) return false;
        r.touched=true;
        if (!region(reg,4) || !io.store32(reg,word)) return fail(Result::Access);
        return live();
    }
    bool same(unsigned reg, uint32_t expected, uint32_t mask=UINT32_MAX) {
        uint32_t word=0;
        return get(reg,word) && ((word&mask)==expected || fail(Result::Busy));
    }
    // DWC3 write-64-hi-lo-quirk applies only to ERSTBA. The remaining
    // pointers use xhci_write_64's low/high order (Linux xhci-mem.c).
    bool pair(unsigned reg, uint32_t low, uint32_t readMask=UINT32_MAX) {
        const bool table=reg==caps.ir()+16;
        if (!set(table?reg+4:reg,table?0:low)) return false;
        io.fence();
        return set(table?reg:reg+4,table?low:0) && same(reg,low&readMask,readMask) && same(reg+4,0);
    }
    bool commandRing() {
        if (!pair(caps.op+0x18,iova(commands)|1,14)) return false;
        uint32_t v=0;
        // CRCR may be read-as-zero. Where readable, reject a stale base.
        return get(caps.op+0x18,v) && (!(v&~1u) || v==(iova(commands)|1) || fail(Result::Busy));
    }
    bool delay(unsigned us) {
        if (!live()) return false;
        io.delayUs(us);
        return live();
    }
    bool health(bool starting=false) {
        uint32_t status=0;
        if (!get(caps.op+4,status)) return false;
        if ((status&0x1f04) || (!starting && (status&1))) return fail(Result::Controller);
        running=!(status&1);
        return true;
    }
    bool port(uint32_t &s, bool initial=false) {
        if (!get(caps.port(root),s)) return false;
        if (s&((1u<<20)|8)) return fail(Result::Overcurrent);
        if ((s&0x201)!=0x201 || (!initial && (s&(1u<<17))) || (s&(1u<<23)))
            return fail(Result::Port);
        if (ready && ((s&0x1f2)!=2 || ((s>>10)&15)!=speed || (s&(1u<<31)))) return fail(Result::Port);
        return true;
    }
    bool stopped() {
        // Require inactive IRQs and empty queues. CRCR pointer and RCS can
        // be read-as-zero. Never accept an already active command ring.
        const unsigned op=caps.op, ir=caps.ir();
        uint32_t size=0;
        return same(op,0) && same(op+4,1,0x1f05) && get(op+8,size) &&
               ((size&1) || fail(Result::Geometry)) && same(op+0x18,0,~1u) &&
               same(op+0x1c,0) && same(op+0x30,0) && same(op+0x34,0) &&
               same(op+0x38,0) && same(ir,0,3) && same(ir+8,0) && same(ir+16,0) &&
               same(ir+20,0) && same(ir+24,0) && same(ir+28,0);
    }
    bool start() {
        r.step=Step::Setup;
        const unsigned op=caps.op, ir=caps.ir();
        if (!live()) return false;
        mem.init(caps);
        io.fence();
        const unsigned slots=inputRun?5:storage?2:1;
        if (!stopped() || !set(op+0x38,slots) || !same(op+0x38,slots) ||
            !pair(op+0x30,iova(dcbaa)) || !commandRing() ||
            !set(ir+8,1) || !same(ir+8,1) || !pair(ir+16,iova(erst)) ||
            !pair(ir+24,iova(events)) || !same(ir,0,3)) return false;
        r.step=Step::Start;
        io.fence();
        if (!set(op,1) || !same(op,1)) return false;
        for (unsigned n=0;n<200;++n) {
            if (!health(true)) return false;
            if (running) return true;
            if (!delay(100)) return false;
        }
        return fail(Result::Timeout);
    }
    bool preparePort() {
        r.step=Step::Port;
        constexpr uint32_t csc=1u<<17, prc=1u<<21, reset=16;
        // PORTSC RWS only: PLS without LWS, current power, LED and wake
        // policy. Never write PED, trigger a warm reset or source VBUS.
        constexpr uint32_t keep=0x0e00c3e0;
        const unsigned reg=caps.port(root);
        uint32_t s=0;
        // Starting the xHC can precede PHY link training. Wait for the
        // first connection only. Never wait through a witnessed detach.
        bool connected=false;
        for (unsigned ms=0;;++ms) {
            if (!health() || !get(reg,s)) return false;
            if (s&((1u<<20)|8)) return fail(Result::Overcurrent);
            if (!(s&0x200) || (s&(1u<<23)) || (connected && !(s&1))) return fail(Result::Port);
            connected=s&1;
            if (connected && (root==caps.usb2 || (s&0x1f2)==2)) break;
            if (ms==150 || (s&((1u<<31)|reset))) return fail(Result::Port);
            if (!delay(1000)) return false;
        }
        if (!port(s,true)) return false;
        if (root==caps.usb3) {
            // A trained SuperSpeed link has already completed reset and
            // reached U0. Never issue the USB2 PR or a USB3 warm reset.
            if ((s&0x1f2)!=2 || (s&((1u<<31)|(1u<<19)|prc))) return fail(Result::Port);
            speed=(s>>10)&15;
            if (!(caps.speeds&(1u<<speed)) || !mbps(speed) || mbps(speed)>maxUsb3Mbps)
                return fail(Result::Speed);
            ready=true;
            if ((s&csc) && !set(reg,(s&keep)|csc)) return false;
            return delay(10000) && health() && port(s);
        }
        if (s&(reset|prc|2)) return fail(Result::Busy);
        if ((s&csc) && !set(reg,(s&keep)|csc)) return false;
        for (unsigned i=0;i<10;++i) {
            if (!delay(10000) || !health() || !port(s)) return false;
            if (s&(reset|prc|2)) return fail(Result::Busy);
        }
        if (!set(reg,(s&keep)|reset)) return false;
        for (unsigned i=0;i<200;++i) {
            if (!delay(1000) || !health() || !port(s)) return false;
            if ((s&reset) || !(s&prc)) continue;
            speed=(s>>10)&15;
            if ((s&0x1e2)!=2 || !(caps.usb2Speeds&(1u<<speed)) ||
                (speed!=hid::High && (!directAllowed || !inputRun || !highSpeed ||
                 (speed!=hid::Full && speed!=hid::Low)))) return fail(Result::Speed);
            ready=true;
            if (!set(reg,(s&keep)|prc) || !delay(10000) || !health() || !port(s)) return false;
            return !(s&prc) || fail(Result::Port);
        }
        return fail(Result::Timeout);
    }

    bool waitEvent(unsigned trb, unsigned slot, bool transfer, unsigned target=1) {
        unsigned changes=0;
        for (unsigned poll=0;poll<5000;++poll) {
            uint32_t s=0;
            if (!health() || !port(s)) return false;
            if (next>=ringSize-1) return fail(Result::Unexpected);
            const unsigned off=events+16*next;
            if (!(mem.p[off+12]&1)) {
                if (!delay(100)) return false;
                continue;
            }
            io.fence(); // device published the event cycle bit last
            const uint32_t a=mem.get(off), b=mem.get(off+4), c=mem.get(off+8), d=mem.get(off+12);
            const unsigned type=(d>>10)&63;
            if (inputRun) r.trace.code=c>>24;
            if (storage) r.media.code=c>>24;
            if (!(d&1) || (c>>24)!=1) return fail(Result::Completion);
            if (type==34) {
                const unsigned id=a>>24;
                if (!id || id>caps.ports || (a&0xffffff) || b || ++changes>4)
                    return fail(Result::Unexpected);
                // A USB3 hub can signal both ports. No companion writes.
                if (id!=root) {
                    uint32_t other=0;
                    if (!get(caps.port(id),other)) return false;
                    if (other&((1u<<20)|8)) return fail(Result::Overcurrent);
                }
            } else {
                if (type!=(transfer?32u:33u) || b || a!=iova(trb) || (d>>24)!=slot ||
                    (c&0xffffff) || (transfer && (((d>>16)&31)!=target || (d&4))))
                    return fail(Result::Unexpected);
            }
            ++next;
            io.fence();
            if (!pair(caps.ir()+24,iova(events+16*next)|8,~8u)) return false;
            if (type==34) continue;
            ++r.completions;
            return live() && port(s);
        }
        return fail(Result::Timeout);
    }
    bool submit(unsigned offset, bool transfer, unsigned slot, unsigned tail=32, unsigned target=1) {
        uint32_t s=0;
        if (!health() || !port(s)) return false;
        io.fence();
        mem.p[offset+12]|=1;
        io.fence();
        if (!set(caps.door+(transfer?4*slot:0),transfer?target:0)) return false;
        return waitEvent(offset+(transfer?tail:0),slot,transfer,target);
    }
    bool command(Step step, unsigned type, unsigned slot, unsigned arg=0, unsigned extra=0) {
        r.step=step;
        if (!live()) return false;
        if (cmd>=(retainedSpeed?7u:6u)) return fail(Result::Unexpected);
        const unsigned off=commands+16*cmd++;
        mem.trb(off,arg,0,0,(type<<10)|extra);
        return submit(off,false,slot);
    }
    bool descriptor(Step step, unsigned index, unsigned bytes, uint8_t *copy=nullptr) {
        r.step=step;
        if (!live()) return false;
        if (!mem.request(index,bytes,retainedSpeed!=0)) return fail(Result::Descriptor);
        if (!submit(Area::setup((retainedSpeed?5:0)+index),true,1)) return false;
        io.fence();
        if (copy) for (unsigned i=0;i<bytes;++i) copy[i]=mem.p[buffer+i];
        return live();
    }
    bool query(Step step,Query q,unsigned arg,unsigned bytes,uint8_t *dst=nullptr) {
        r.step=step;
        if (!live()) return false;
        const unsigned off=cursor;
        // An inherited PIPE authorizes a standard BOS read at address
        // state, not a configuration, feature, or hub-class operation.
        const bool bos=pipeGrant && link==Link::Usb3 && root==caps.usb3 &&
            (speed==4 || speed==5) && q==Query::Bos && !arg && dst &&
            ((step==Step::BosHeader && bytes==HubBos::headerBytes && cursor==Area::setup(3)) ||
             (step==Step::BosBody && bytes>=15 && cursor==Area::setup(4)));
        if ((!granted && !(inputRun && root==caps.usb2) && !bos) ||
            !mem.query(cursor,q,arg,bytes,speed)) return fail(Result::Configuration);
        if (q==Query::Enable) r.configurationUnresolved=true;
        if (!submit(off,true,1,bytes?32:16)) return false;
        io.fence();
        if (dst) for (unsigned i=0;i<bytes;++i) dst[i]=mem.p[buffer+i];
        return live();
    }
    bool active(Step step,unsigned number) {
        if (!query(step,Query::Active,0,1)) return false;
        return mem.p[buffer]==number || fail(Result::Configuration);
    }
    bool powered(Step step) {
        if (!query(step,Query::Power,0,2)) return false;
        // Self-powered bit must remain set before and after configuration.
        const unsigned v=mem.get(buffer)&65535;
        return ((v&1) && !(v&(speed==3?0xfffc:0xffe0))) || fail(Result::Power);
    }
    bool healthyHub() {
        if (!query(Step::HubStatus,Query::Status,0,4)) return false;
        const unsigned v=mem.get(buffer);
        if (v&0x20002) return fail(Result::Overcurrent);
        if (v&0x10001) return fail(Result::Power);
        return !v || fail(Result::Class);
    }
    bool boundary(const HubConfig &config) {
        return powered(Step::HubStatus) && active(Step::HubStatus,config.number) && healthyHub();
    }
    bool checkBos() {
        uint8_t head[HubBos::headerBytes]{}, body[HubBos::maxBytes]{};
        if (!query(Step::BosHeader,Query::Bos,0,sizeof head,head)) return false;
        const unsigned n=HubBos::size(head);
        if (!n) return fail(Result::Capability);
        const bool complete=query(Step::BosBody,Query::Bos,0,n,body);
        const bool ok=complete && HubBos::parse(head,body,n,speed) &&
            (!storage || r.media.rates.collect(body,n));
        // Erase opaque capabilities after the completed transfer. Do not
        // touch a DMA buffer after loss of its lease or a failed transfer.
        volatile uint8_t *bytes=body;
        for (unsigned i=0;i<n;++i) bytes[i]=0;
        if (!complete || !live()) return false;
        for (unsigned i=0;i<n;++i) mem.p[buffer+i]=0;
        return ok || fail(Result::Capability);
    }
    bool readClass(const HubConfig &config,HubDetails &details) {
        uint8_t head[12]{},body[HubDetails::maxBytes]{};
        const unsigned first=speed==3?9:12;
        if (!query(Step::HubHeader,Query::Hub,0,first,head)) return false;
        const unsigned n=HubDetails::size(head,first,speed);
        if (!n || n<first || n>sizeof body) return fail(Result::Class);
        if (n>first) {
            if (!query(Step::HubBody,Query::Hub,0,n,body)) return false;
            for (unsigned i=0;i<first;++i) if (head[i]!=body[i]) return fail(Result::Class);
        }
        if (!HubDetails::parse(n>first?body:head,n,speed,config,details)) return fail(Result::Class);
        // Leave the link TRB untouched even on a 31-port HS hub. Budget
        // three TRBs each for the initial descriptors (3), budget (2),
        // select (3), class descriptor (2), boundaries (9), release (2)
        // and even the two SS-only BOS transfers.
        static_assert(3*(23+2*HubDetails::maxPorts)<ringSize, "EP0 ring capacity");
        uint32_t previous[HubDetails::maxPorts]{};
        if (!boundary(config)) return false;
        for (unsigned pass=0;pass<2;++pass) {
            for (unsigned i=0;i<details.ports;++i) {
                const unsigned id=pass?details.ports-i:i+1;
                if (!query(Step::PortStatus,Query::Port,id,4)) return false;
                const uint32_t raw=mem.get(buffer);
                const auto state=details.port(id,speed,raw);
                if (state==HubDetails::State::Fault) return fail(Result::Overcurrent);
                if (state!=HubDetails::State::Ok) return fail(Result::Class);
                // Compare *all* status and latched change bits. Never
                // clear a change or call this a debounced connection.
                if (pass && previous[id-1]!=raw) {
                    if (!boundary(config)) return false;
                    r.step=Step::PortStatus;
                    return fail(Result::PortChanged);
                }
                previous[id-1]=raw;
            }
            if (!boundary(config)) return false;
        }
        return true;
    }
    bool survey(const HubConfig &config, uint32_t identity) {
        r.step=Step::Budget;
        if (!grant.owner || !grant.check || !(identity&65535) || (identity&65535)==65535 ||
            identity!=grant.identity || !config.selfPowered || !grant.maxMa ||
            config.maxMa>grant.maxMa || route.source || ((route.status>>16)&7)!=3)
            return fail(Result::Power);
        requestedMa=config.maxMa;
        granted=true;
        if (speed!=3 && !checkBos()) return false;
        if (!active(Step::Budget,0) || !powered(Step::Budget)) return false;
        const unsigned addr=mem.get(outCtx+12)&255;
        if (!mem.interrupt(caps,root,speed,config)) return fail(Result::Configuration);
        if (!command(Step::Configure,12,1,iova(inCtx),1u<<24)) return false;
        io.fence();
        if (!mem.configured(caps,root,speed,config,addr)) return fail(Result::Configuration);
        if (!query(Step::Select,Query::Enable,config.number,0) ||
            !active(Step::Select,config.number) || !powered(Step::Select)) return false;
        HubDetails details{};
        const bool ok=readClass(config,details);
        const auto reason=r.result;
        const auto where=r.step;
        // A malformed class descriptor or a downstream change does not
        // poison EP0. Never send after lost power, authorization or IO.
        if (!ok && reason!=Result::Class && reason!=Result::PortChanged) return false;
        if (!query(Step::Release,Query::Release,0,0) || !active(Step::Release,0)) return false;
        r.configurationUnresolved=false;
        if (!command(Step::Deconfigure,12,1,0,(1u<<24)|(1u<<9))) return false;
        io.fence();
        if (!mem.addressed(caps,root,speed) || (mem.get(outCtx+12)&255)!=addr ||
            (mem.get(outCtx+Area::dci(config)*caps.stride)&7)) return fail(Result::Configuration);
        if (!ok) { r.step=where; return fail(reason); }
        r.details=details;
        return true;
    }
    // Hand the same DMA window and cursors to the HID worker. Do not
    // reinitialise a running controller, recycle slots across insertions or
    // infer an outlet grant from a powered dock. Every doorbell checks the owner.
    template<class Owner> struct InputBus {
        Probe &p;
        Owner &owner;
        uint32_t id;
        unsigned base;
        bool external;
        bool live(uint64_t g) { return g==p.plan.generation && p.live(); }
        bool power(unsigned ma) {
            if (p.speed==hid::Full || p.speed==hid::Low) {
                // Only unconfigured EP0 reads precede identity. An actual
                // address, not a guessed VID/PID, binds the unit load.
                if (!p.directAllowed || external || base || ma>100) return false;
                return id ? owner.permit(id,100,false) : !ma && p.live();
            }
            return ma<=500 && base<=500-ma && owner.permit(id,base+ma,external);
        }
        void fence() { p.io.fence(); }
        bool load32(unsigned off,uint32_t &v) { return p.get(off,v); }
        bool store32(unsigned off,uint32_t v) { return p.set(off,v); }
        void delayUs(unsigned us) { p.io.delayUs(us); }
    };
    template<class Owner>
    bool inputs(Owner &owner,HubConfig cfg,uint32_t id) {
        r.step=Step::Budget;
        if (directAllowed && (speed==hid::Full || speed==hid::Low)) {
            if (!highSpeed || id || cfg.number || !live()) return fail(Result::Power);
            InputBus<Owner> bus{*this,owner,0,0,false};
            hid::Transport<InputBus<Owner>> tx(bus,mem,caps,100);
            if (!tx.beginRoot(plan.generation,root,speed,cmd,next))
                return fail(Result::Address);
            return pollInput(owner,bus,tx,cfg,true);
        }
        if (speed!=3 || !cfg.protocol || cfg.protocol>2 || !(id&65535) ||
            (id&65535)==65535 || !active(Step::Budget,0) ||
            !query(Step::Budget,Query::Power,0,2)) return false;
        const unsigned supply=mem.get(buffer)&65535;
        if (supply>1 || (supply && !cfg.selfPowered)) return fail(Result::Power);
        // Dual-powered products can report bus power in the default state.
        // A change after configuration is never a grant to draw more.
        cfg.selfPowered=bool(supply);
        if ((switches || systemBus) && !cfg.selfPowered) return fail(Result::Power);
        if (!owner.permit(id,500,cfg.selfPowered) || !live()) return fail(Result::Power);
        const unsigned addr=mem.get(outCtx+12)&255;
        if (!mem.interrupt(caps,root,speed,cfg)) return fail(Result::Configuration);
        if (!command(Step::Configure,12,1,iova(inCtx),1u<<24)) return false;
        io.fence();
        if (!mem.configured(caps,root,speed,cfg,addr)) return fail(Result::Configuration);
        if (!owner.permit(id,500,cfg.selfPowered) || !query(Step::Select,Query::Enable,cfg.number,0) ||
            !active(Step::Select,cfg.number) || !query(Step::Select,Query::Power,0,2)) return false;
        if ((mem.get(buffer)&65535)!=supply) return fail(Result::Power);
        uint8_t first[9]{},body[HubDetails::maxBytes]{};
        if (!query(Step::HubHeader,Query::Hub,0,sizeof first,first)) return false;
        const unsigned n=HubDetails::size(first,sizeof first,speed);
        if (n<sizeof first || n>sizeof body || first[2]>15) return fail(Result::Class);
        if (n>sizeof first) {
            if (!query(Step::HubBody,Query::Hub,0,n,body)) return false;
            for (unsigned j=0;j<sizeof first;++j) if (first[j]!=body[j]) return fail(Result::Class);
        }
        auto &details=r.details;
        if (!HubDetails::parse(n>sizeof first?body:first,n,speed,cfg,details) ||
            !details.ttBits) return fail(Result::Class);
        if (!healthyHub()) return false;
        const unsigned base=cfg.maxMa>details.controllerMa?cfg.maxMa:details.controllerMa;
        r.trace.ports=details.ports;
        r.trace.controllerMa=details.controllerMa;
        r.trace.budgetMa=cfg.maxMa;
        r.trace.powerGoodMs=details.powerGoodMs;
        if (!cfg.selfPowered && (details.ports>4 || base+100*details.ports>500))
            return fail(Result::Power);
        for (unsigned left=details.powerGoodMs;left;) {
            const unsigned chunk=left>=10?10:left;
            if (!delay(chunk*1000)) return false;
            left-=chunk;
        }
        r.step=Step::HubContext;
        InputBus<Owner> bus{*this,owner,id,base,cfg.selfPowered};
        hid::Transport<InputBus<Owner>> tx(bus,mem,caps,cfg.selfPowered?500:100,switches);
        if (!tx.begin(plan.generation,1,root,details.ttBits,cmd,next,(cursor-control)/16,details.ports)) {
            r.trace.code=tx.completion();
            return fail(Result::Configuration);
        }
        if (systemBus) return pollNative(owner,bus,tx,cfg);
        return pollInput(owner,bus,tx,cfg,false);
    }
    template<class Owner,class Transfer>
    bool pollNative(Owner &owner,InputBus<Owner> &bus,Transfer &tx,const HubConfig &cfg) {
        r.step=Step::Input;
        if (!systemBus || !systemBus->portal.available() || !keepInput ||
            !highSpeed || directAllowed || (desktop && (switches || !desktop->available())) || pipeGrant ||
            link!=Link::Usb2 || !cfg.selfPowered || !bus.external || speed!=hid::High ||
            !owner.more() || !live() || keepInput(io,0,0,0)!=1) return fail(Result::Power);
        native::Engine<Transfer,native::Portal> engine(tx,systemBus->portal,systemBus->state);
        bool ok=engine.begin(plan.generation,root,bus.id,cfg,r.details,switches);
        bool closed=false;
        // Exactly one poller owns DMA throughout setup, scanout and
        // teardown. The IOKit work loop only accesses the mailbox.
        auto poll=[&]() -> int {
            if (!owner.more() || !live() || !engine.poll(owner.nowMs())) return -1;
            if (r.inputs<engine.count()) r.inputs=engine.count();
            return keepInput(io,engine.count(),engine.keyboardReports(),engine.mouseReports());
        };
        if (desktop) {
            ok=ok && engine.displayReady(owner.nowMs()) && poll()==1 && desktop->enter(poll);
            closed=ok && desktop->finished;
        } else while (ok && owner.more()) {
            const int decision=poll();
            if (decision==2) {closed=true;break;}
            if (decision!=1 || !delay(4000)) ok=false;
        }
        engine.stop();
        const auto &snapshot=engine.snapshot();
        r.trace.powered=snapshot.powered; r.trace.connected=snapshot.connected;
        r.trace.enabled=snapshot.enabled; r.trace.changed=snapshot.changed;
        r.trace.code=tx.completion(); r.trace.portsc=tx.portStatus();
        r.keyboardReports=engine.keyboardReports();
        r.mouseReports=engine.mouseReports();
        r.inputError=unsigned(engine.failure());
        r.trace.issued=engine.switchesIssued(); r.trace.raised=engine.switchesPending();
        if (!ok || !closed || r.inputError || r.trace.raised || !tx.live(plan.generation)) return fail(Result::Changed);
        if (!tx.finish()) {r.trace.code=tx.completion();return fail(Result::Controller);}
        r.configurationUnresolved=false;
        return true;
    }
    template<class Owner,class Transfer>
    bool pollInput(Owner &owner,InputBus<Owner> &bus,Transfer &tx,HubConfig cfg,bool direct) {
        using Input=hid::Session<Transfer,decltype(owner.sink)>;
        if (desktop) {
            if (!desktop->available() || !keepInput || switches || !highSpeed || directAllowed ||
                direct || speed!=hid::High || !cfg.selfPowered || link!=Link::Usb2)
                return fail(Result::Power);
            static_assert(sizeof(Input)<=sizeof desktop->storage && alignof(Input)<=alignof(nx_dock::Service));
            auto *session=new(desktop->storage) Input(tx,owner.sink,false);
            const bool ok=pollLoop(owner,bus,tx,cfg,false,*session);
            session->~Input();
            for (auto &cell:desktop->storage) cell=0;
            return ok;
        }
        return standalone(owner,bus,tx,cfg,direct);
    }
    template<class Owner,class Transfer>
    __attribute__((noinline)) bool standalone(Owner &owner,InputBus<Owner> &bus,Transfer &tx,HubConfig cfg,bool direct) {
        hid::Session<Transfer,decltype(owner.sink)> input(tx,owner.sink,switches);
        return pollLoop(owner,bus,tx,cfg,direct,input);
    }
    template<class Owner,class Transfer,class Input>
    bool pollLoop(Owner &owner,InputBus<Owner> &bus,Transfer &tx,HubConfig cfg,bool direct,Input &session) {
        r.step=Step::Input;
        bool ok=direct ? session.startRoot(plan.generation,speed,[&](uint32_t id) {
            if (!id || bus.id || !live()) return false;
            bus.id=id;
            return bus.power(100);
        }) : session.start(plan.generation,1,root,cfg,r.details);
        if (direct) {
            r.trace.budgetMa=session.rootMa();
            r.configurationUnresolved=tx.unresolved();
            if (ok) r.directConfig=session.configuration();
        }
        const auto startMs=owner.nowMs();
        bool sustained=false;
        while (ok && owner.more()) {
            const auto now=owner.nowMs();
            if (now<startMs) { ok=false; break; }
            if (!sustained && now-startMs>=800) break;
            ok=session.poll(now);
            if (r.inputs<session.count()) r.inputs=session.count();
            if (ok && keepInput && (session.count() || sustained || session.waitingForInput())) {
                const int decision=keepInput(io,session.count(),session.keyboardReports(),session.mouseReports());
                if (decision<0 || (sustained && !decision)) { ok=false; break; }
                if (decision==2) break;
                sustained=decision==1;
                if (desktop) {
                    // Only a successful first poll and a live lease may
                    // enter video mode. The very same owner continues
                    // operating the endpoints until the display returns.
                    auto poll=[&]() -> int {
                        if (!owner.more() || !live() || !session.poll(owner.nowMs())) return -1;
                        if (r.inputs<session.count()) r.inputs=session.count();
                        return keepInput(io,session.count(),session.keyboardReports(),session.mouseReports());
                    };
                    ok=sustained && desktop->enter(poll);
                    break;
                }
                if (!sustained) keepInput=nullptr;
            }
            if (ok && !delay(sustained?4000:2000)) ok=false;
        }
        if (desktop && !desktop->finished) ok=false;
        session.stop();
        const auto &snapshot=session.snapshot();
        r.trace.powered=snapshot.powered; r.trace.connected=snapshot.connected;
        r.trace.enabled=snapshot.enabled; r.trace.changed=snapshot.changed;
        r.trace.code=tx.completion();
        r.trace.portsc=tx.portStatus();
        r.trace.secondary=session.secondaryPorts(); r.trace.behind=session.secondaryInputs();
        r.trace.wheels=session.wheels();
        r.trace.issued=session.switchesIssued(); r.trace.raised=session.switchesPending();
        if (r.trace.raised || session.failure()!=hid::Failure::None) ok=false;
        r.keyboardReports=session.keyboardReports();
        r.mouseReports=session.mouseReports();
        r.inputError=unsigned(session.failure());
        if (!ok || !tx.live(plan.generation)) {
            if (direct && session.failure()==hid::Failure::Power) return fail(Result::Power);
            if (direct && session.failure()==hid::Failure::Unsupported) return fail(Result::OtherDevice);
            return fail(Result::Changed);
        }
        // EP0 and command cursors now belong to the wrapping transport.
        // Do not issue the old single-use Disable Slot at a stale offset.
        if (!tx.finish()) {
            r.trace.code=tx.completion();
            return fail(Result::Controller);
        }
        r.configurationUnresolved=false;
        return true;
    }
    bool readHubConfig(unsigned protocol,HubConfig &config) {
        uint8_t header[HubConfig::headerBytes]{}, body[HubConfig::maxBytes]{};
        if (!descriptor(Step::ConfigHeader,1,sizeof header,header)) return false;
        const unsigned bytes=HubConfig::size(header,speed,protocol);
        if (!bytes || bytes>sizeof body) return fail(Result::Descriptor);
        if (!descriptor(Step::ConfigBody,2,bytes,body)) return false;
        return HubConfig::parse(header,body,bytes,speed,protocol,config) || fail(Result::Descriptor);
    }
    bool companion(const HubConfig &ss) {
        if (!pipeGrant || link!=Link::Usb3 || !inputRun || switches ||
            root!=caps.usb3 || !caps.usb2 || caps.usb2==root || retainedSpeed ||
            (speed!=4 && speed!=5) || ss.protocol!=3 || !ss.selfPowered ||
            cursor!=Area::setup(5) || cmd!=3 || granted || r.configurationUnresolved)
            return fail(Result::Power);
        // The SS half remains in the unconfigured state. Wait for the
        // exact Disable Slot response before retiring either context.
        if (!command(Step::Disable,10,1,0,1u<<24) || !live()) return false;
        io.fence();
        retainedSpeed=speed;
        root=caps.usb2; speed=0; ready=false;
        if (!live()) return false;
        for (unsigned i=0;i<33*caps.stride;i+=4) mem.put(inCtx+i,0);
        for (unsigned i=0;i<32*caps.stride;i+=4) mem.put(outCtx+i,0);
        io.fence();
        if (!preparePort() || speed!=hid::High ||
            !command(Step::Enable,9,1,0,caps.hsSlot<<16)) return false;
        mem.address(caps,root,speed,true);
        if (!command(Step::Address,11,1,iova(inCtx),1u<<24)) return false;
        io.fence();
        if (!mem.addressed(caps,root,speed)) return fail(Result::Address);
        if (!delay(2000) || !descriptor(Step::Read,0,18)) return false;
        bool hub=false;
        unsigned protocol=0;
        if (!mem.device(speed,hub,protocol) || !hub || !protocol) return fail(Result::Descriptor);
        const uint32_t id=mem.get(buffer+8);
        HubConfig hs{};
        if (!readHubConfig(protocol,hs)) return false;
        if (!hs.selfPowered) return fail(Result::Power);
        cursor=Area::setup(8);
        if (!inputRun(*this,inputOwner,hs,id)) return false;
        if (!live() || r.configurationUnresolved || r.inputError) return fail(Result::Changed);
        r.config=hs;
        r.result=Result::Hub;
        return true;
    }
    struct MediaBus {
        Probe &p;
        bool live() {
            uint32_t s=0;
            return p.storage && p.pipeGrant && p.root==p.caps.usb3 &&
                p.health() && p.port(s) && !(s&0x80fe0000u);
        }
        void fence() {p.io.fence();}
        bool wait(unsigned ms) {
            for (;ms;--ms) if (!p.delay(1000)) return false;
            return live();
        }
        bool ring(unsigned off,unsigned id,unsigned target,unsigned tail) {
            if (!live() || !id || id>2 || target>31 || (target>1 && id!=2) ||
                (off&15) || tail>32 || off>=dma::kBytes-48) return false;
            return p.submit(off,target!=0,id,tail,target);
        }
    };
    bool marker(const HubConfig &config,uint32_t id) {
        r.step=Step::Storage;
        if (!storage || !pipeGrant || link!=Link::Usb3 || root!=caps.usb3 || inputRun ||
            highSpeed || switches || desktop || grant.check || requestedMa || granted ||
            !id || !(id&65535) || (id&65535)==65535 || !config.selfPowered ||
            cmd!=3 || cursor!=Area::setup(5)) return fail(Result::Power);
        MediaBus bus{*this};
        ssread::Transport transfer(bus,mem,caps,root,speed,r.media,config,r.details);
        const bool pass=transfer.run();
        r.configurationUnresolved=transfer.unresolved();
        if (!pass || r.configurationUnresolved || !r.media.done()) {
            if (r.result==Result::Geometry) return fail(Result::Configuration);
            return false;
        }
        r.config=config;
        r.result=Result::Marker;
        return true;
    }
    bool inspect() {
        // The live stream grant must cover this exact Wire S1 layout, not
        // merely a matching SID or the presence of plausible tables.
        if (highSpeed) {
            if (link!=Link::Usb2 || grant.check || route.mode!=nx_qmp::Mode::None) return false;
        } else if (inheritedPipe) {
            if (link!=Link::Usb3 || grant.check || !pipeGrant || route.mode!=nx_qmp::Mode::None ||
                !contact.valid || contact.generation!=plan.generation ||
                (contact.status!=0x402b0000 && contact.status!=0x802b0000)) return false;
        } else if (!contact.matches(route) || route.data!=nx_qmp::Data::Host ||
                   (link==Link::Usb3 && !route.usb3())) return false;
        const bool translation=privateVm ?
            plan.tcr==0x80a03020 && (plan.cbar&~255u)==0x1f300 && (plan.cbar&255u) :
            plan.tcr==0x803020 && plan.cbar==0x1f300;
        if (!plan.generation || (link!=Link::Usb2 && link!=Link::Usb3) ||
            !translation || plan.tcr2!=0x38001 || plan.mair!=0xff44 ||
            plan.sctlr!=0xc01027 || plan.cba2r!=1 ||
            !owned() || !current() ||
            !dma::detail::walkWireTables(io,w,plan,plan.ttbr0) || !owned()) return false;
        r.step=Step::Capabilities;
        r.result=Result::Geometry;
        if (!identify([&](unsigned reg,uint32_t &v){return get(reg,v);},caps)) return false;
        root=link==Link::Usb3?caps.usb3:caps.usb2;
        if (!root || (inputRun && link==Link::Usb3 && (!pipeGrant || !caps.usb2 ||
            switches || (!inheritedPipe && route.mode!=nx_qmp::Mode::Usb3)))) return false;
        if (storage) {
            uint32_t slots=0;
            if (!pipeGrant || link!=Link::Usb3 || inputRun || highSpeed || switches ||
                caps.pads>17 || !get(4,slots) || (slots&255)<2) return fail(Result::Geometry);
        }
        if (inputRun) {
            uint32_t slots=0;
            if (caps.pads>17 || !get(4,slots) || (slots&255)<5) return fail(Result::Geometry);
        }
        const unsigned slotType=link==Link::Usb3?caps.ssSlot:caps.hsSlot;
        r.step=Step::Stopped;
        if (!stopped() || !start() || !preparePort() ||
            !command(Step::Test,23,0) || !command(Step::Enable,9,1,0,slotType<<16)) return false;
        mem.address(caps,root,speed);
        if (!command(Step::Address,11,1,iova(inCtx),1u<<24)) return false;
        io.fence();
        if (!mem.addressed(caps,root,speed)) return fail(Result::Address);
        if (!delay(2000)) return false;
        if (speed==hid::Full || speed==hid::Low) {
            if (switches) return fail(Result::Power);
            if (!directAllowed || !inputRun || !highSpeed) return fail(Result::Speed);
            if (!inputRun(*this,inputOwner,{},0)) return false;
            if (!r.inputs || !r.directConfig || r.configurationUnresolved) return fail(Result::Configuration);
            r.result=Result::DirectInput;
            return true;
        }
        if (!descriptor(Step::Read,0,18)) return false;
        bool hub=false;
        unsigned protocol=0;
        if (!mem.device(speed,hub,protocol)) return fail(Result::Descriptor);
        const uint32_t identity=mem.get(buffer+8);
        HubConfig config{};
        if (hub) {
            if (!readHubConfig(protocol,config)) return false;
            if (pipeGrant && !checkBos()) return false;
            if (storage) return marker(config,identity);
            if (inputRun && pipeGrant) return companion(config);
            if (inputRun) {
                if (!inputRun(*this,inputOwner,config,identity)) return false;
                r.config=config;
                r.result=Result::Hub;
                return true;
            }
            if (grant.check && !survey(config,identity)) return false;
        }
        if (!command(Step::Disable,10,1,0,1u<<24)) return false;
        r.config=config;
        r.result=hub?Result::Hub:Result::OtherDevice;
        return true;
    }
    bool stop() {
        // No dependence on the cable during teardown. A revoked hardware
        // lease forbids even a stop write. Never recycle memory on failure.
        if (!owned() || !io.store32(caps.op,0)) return false;
        io.fence();
        for (unsigned i=0;i<200;++i) {
            uint32_t st=0, ctl=0;
            if (!owned() || !io.load32(caps.op+4,st) || (st&0x1f04)) return false;
            if (st&1) {
                if (!owned() || !io.load32(caps.op,ctl) || ctl || !owned()) return false;
                io.fence();
                return true;
            }
            io.delayUs(100);
        }
        return false;
    }
public:
    Probe(Bus &b, dma::Window area, const dma::Config &cfg, const nx_qmp::Route &expected,
          const nx_qmp::Contact &cc, Link kind)
        : io(b), w(area), plan(cfg), route(expected), contact(cc), link(kind), mem{area.data} {}
    Probe(const Probe &)=delete;
    Probe &operator=(const Probe &)=delete;
    template<class Owner> Report runHid(Owner &owner) {
        if (used || (link!=Link::Usb2 && !(pipeGrant && link==Link::Usb3)) || grant.check) return {};
        inputOwner=&owner;
        inputRun=[](Probe &p,void *ctx,HubConfig cfg,uint32_t id) {
            return p.inputs(*static_cast<Owner *>(ctx),cfg,id);
        };
        return run();
    }
    Report runExternal(const HubGrant &allow) {
        if (used || highSpeed || !allow.owner || !allow.check || !allow.identity || !allow.maxMa ||
            route.source || ((route.status>>16)&7)!=3) return {};
        grant=allow;
        return run();
    }
    Report run() {
        if (used) return {};
        used=true;
        const bool done=inspect();
        if (r.touched) {
            r.halted=stop();
            if (storage && r.halted && owned()) {
                // Only the parked, still-owned mapping may be cleared,
                // including when media validation failed after a read.
                io.fence();
                for (unsigned i=ssread::cbw;i<dma::kBytes;++i) mem.p[i]=0;
                io.fence();
            }
            if (!r.halted) r.result=Result::Retain;
            else if (done && live()) {
                if (r.result==Result::DirectInput) r.directKbps=speed==hid::Low?1500:12000;
                else if (!(inputRun && pipeGrant && !retainedSpeed)) {
                    r.linkMbps=mbps(speed);
                    if (retainedSpeed && r.result==Result::Hub) r.companionMbps=mbps(retainedSpeed);
                }
            }
        }
        if (!r.linkMbps) { r.config={}; r.details={}; }
        if (!r.directKbps) r.directConfig=0;
        return r;
    }
};

// NX729J sm8550.dtsi usb@a600000 and the DWC3 host range of
// QcomDwc3.cpp. Use an already halted, exclusively owned host. Never
// activate host mode, power a port, install a stream or configure a hub
// from the observation path. This one-use adapter reads descriptors only.
//
// Platform contracts:
//   hostHeld binds the generation, allocations, SID, CB and reserved
//   DWC3 and QSCRATCH MMIO mappings to the original owner through HCHalted.
//   It excludes the gadget, AppleUSBXHCI, concurrent DMA and suspend.
//   page() rechecks the pinned allocations under this lease, without
//   the global SMMU lock. Only verifyMapped takes the latter lock.
//   pdSinkHeld covers independently verified power, moisture/OC protection,
//   eUSB2 supplies, clocks/PHY and a live hardware disconnect interlock.
//   qmpHeld additionally covers PIPE and the assigned SuperSpeed lanes.
//   Both MMIO methods serialize revocation with each access. Clock and
//   contact samples use the same ms epoch as nx_port_evidence. All
//   resources stay pinned through teardown, including on any error.
template<class Platform, class Mapper, class Mapping>
class BoardHost {
    friend class Probe<BoardHost>;
    friend bool dma::detail::walkWireTables<BoardHost>(BoardHost &,dma::Window,
                                                       const dma::Config &,uint64_t);
    static constexpr uint64_t core=0x0a600000;
    Platform &hw;
    Mapper &mapper;
    Mapping &stream;
    dma::Reservation slot;
    dma::Window area;
    dma::Config cfg;
    Link kind;
    Wiring wiring;
    bool used=false, independent=false, sourceInput=false, screenInput=false, dataInput=false;
    nx_host_path::Evidence insertion{};
    nx_qmp::Route lanes{};
    nx_qmp::Contact cc{};
    nx_eusb2::Tune tune{};
    uint64_t began=0, last=0, pulsed=0;
    bool watching=false;
    using Pulse=int (*)(Platform &,unsigned,unsigned,unsigned);
    Pulse pulse=nullptr;
    native::Service *systemBus=nullptr;
    bool nativePower=false;
    nx_dock::Service *desktop=nullptr;
    bool switches=false;
    bool pairedRoute() const {
        if (independent || kind!=Link::Usb3 || wiring!=Wiring::InheritedPipe || switches) return false;
        if (!insertion.pan.notices) return lanes==nx_qmp::Route{};
        return lanes.mode==nx_qmp::Mode::Usb3 && lanes.data==nx_qmp::Data::Host && !lanes.source &&
               insertion.alt.mux==1 && lanes.event==insertion.alt.events && cc.matches(lanes);
    }
    static int heartbeat(BoardHost &s,unsigned count,unsigned keys,unsigned mouse) {
        const bool usb2=s.independent && s.kind==Link::Usb2 && s.wiring==Wiring::UtmiOnly;
        if ((!usb2 && !s.pairedRoute()) || !s.pulse || !s.live()) return -1;
        const int rc=s.pulse(s.hw,count,keys,mouse);
        const auto now=s.hw.nowMs();
        if (now<s.last || (s.watching && now-s.pulsed>=500) ||
            (!s.watching && now-s.began>=1000)) return -1;
        if (rc==1) {
            s.pulsed=now;
            s.watching=true;
        }
        return rc;
    }

    bool retained() { return hw.hostHeld(area,cfg,slot); }
    bool owned(dma::Window w,const dma::Config &c) {
        return w.data==area.data && w.bytes==area.bytes && w.tables==area.tables &&
               w.tableBytes==area.tableBytes && c.generation==cfg.generation &&
               c.ttbr0==cfg.ttbr0 && c.dataPa==cfg.dataPa && c.sid==cfg.sid &&
               c.iova==cfg.iova && c.bytes==cfg.bytes && c.tcr==cfg.tcr && c.tcr2==cfg.tcr2 &&
               c.mair==cfg.mair && c.sctlr==cfg.sctlr && c.cbar==cfg.cbar &&
               c.cba2r==cfg.cba2r && retained();
    }
    bool mapped() {
        if (!retained() || !hw.lockStream()) return false;
        const bool ok=stream.verifyMapped(mapper,slot,area,cfg);
        hw.unlockStream();
        return ok && retained();
    }
    bool page(const void *p,dma::Page &out) { return retained() && hw.page(p,out); }
    bool load32(unsigned off,uint32_t &word) {
        return region(off,4) && retained() && hw.readPhysical(core+off,word);
    }
    bool store32(unsigned off,uint32_t word) {
        return region(off,4) && retained() && hw.writeHost(core+off,word);
    }
    void fence() { hw.fence(); }
    void delayUs(unsigned us) { hw.delayUs(us); }
    bool same(uint64_t pa,uint32_t mask,uint32_t expected) {
        uint32_t word=0;
        return live() && hw.readPhysical(pa,word) && word!=UINT32_MAX &&
               (word&mask)==expected;
    }
    bool coreReady() {
        // No DCTL/DSTS reads on the host side. Require PRTCAP=host,
        // CORESOFTRESET clear, the observed NX729J core identity, both
        // USB2 suspend quirks and no forced gadget session in QSCRATCH.
        return same(core+0xc120,UINT32_MAX,0x33313130) &&
               same(core+0xc140,UINT32_MAX,0x4020400a) &&
               same(core+0xc110,0x3800,0x1000) && same(core+0xc118,0x33,1) &&
               same(core+0xc200,(1u<<31)|(1u<<8)|(1u<<6),0) &&
               (kind!=Link::Usb3 || same(core+0xc2c0,(1u<<31)|(1u<<17),0)) &&
               // Do not use D+/D- under an incomplete PIPE-to-UTMI handshake.
               (!independent || same(core+0xf8808,UINT32_MAX,13)) &&
               (kind!=Link::Usb3 || same(core+0xf8808,0x109,0)) &&
               same(core+0xf8810,(1u<<20)|(1u<<28),0) &&
               same(core+0xf8830,1u<<24,0);
    }
    static bool hostRepeater(const nx_port_live::Repeater &r) {
        return r.kind==0x0b0e && r.enable==0x80 && r.ok!=255 && (r.ok&0x80) &&
               r.force==0x40 && r.value==0x40 && r.tuned &&
               (r.tune==nx_eusb2::mainline || r.tune==nx_eusb2::vendor);
    }
    bool sample(bool first) {
        nx_host_path::Evidence a{}, b{};
        nx_port_live::Status port{};
        uint64_t start=0, end=0;
        if (!retained() || !hw.evidence(a,start) || a.pending || !a.port.fresh(start) ||
            !hw.contact(port) || !hostRepeater(port.repeater) ||
            !hw.evidence(b,end) || end<start || end-start>=1000 || start<last) return false;
        const auto result=nx_host_path::assess(a,port,b,end);
        const auto status=b.port.status;
        // Never switch VBUS. Only the explicit input path can consume
        // independently verified, firmware-managed source power.
        const bool inherited=wiring==Wiring::InheritedPipe;
        if (inherited) {
            if (sourceInput || screenInput || dataInput || kind!=Link::Usb3 ||
                !nx_pipe::contact(a,port,b,end)) return false;
        } else if (dataInput) {
            if (sourceInput || screenInput || wiring!=Wiring::UtmiOnly || kind!=Link::Usb2 ||
                !nx_display_usb::dataContact(a,port,b,end)) return false;
        } else if (screenInput) {
            if (sourceInput || wiring!=Wiring::UtmiOnly || kind!=Link::Usb2 ||
                !nx_display_usb::inputContact(a,port,b,end)) return false;
        } else if (sourceInput) {
            if (wiring!=Wiring::UtmiOnly || kind!=Link::Usb2 ||
                !nx_otg::sourceContact(a,port,b,end)) return false;
        } else if (!result.usb2 || (kind==Link::Usb3 && !result.usb3) ||
            ((status>>16)&31)!=11 || (status&0xffff) ||
            (status>>29!=2 && status>>29!=4)) return false;
        const bool plain=!b.pan.notices;
        const auto route=dataInput ? nx_qmp::Route{} :
            nx_qmp::Route::select(b.alt,b.pan,b.port,b.pending,end);
        if (!dataInput && (plain ? ((!inherited && kind!=Link::Usb2) || result.usb3 || route.consistent()) :
            (!route.consistent() || route.source || route.data!=nx_qmp::Data::Host))) return false;
        // Opt in only under a board owner that keeps the UTMI clock
        // selected, locks the live connector and never touches QMP.
        const bool dedicated=wiring==Wiring::UtmiOnly;
        if (!sourceInput && !screenInput && !dataInput && dedicated && (kind!=Link::Usb2 ||
            !nx_qmp::idlePoweredUsb2(b.alt,b.pan,b.port,end))) return false;
        if (first) {
            began=start;
            insertion=b;
            lanes=route;
            independent=(plain && !inherited) || dedicated;
            cc=port.contact();
            tune=port.repeater.tune;
        } else if (((plain && !inherited) || dedicated)!=independent ||
                   (inherited && !nx_pipe::Signature::from(b).same(nx_pipe::Signature::from(insertion))) ||
                   !(lanes==route) || port.pin11!=int((cc.misc>>1)&1) ||
                   port.raw.misc!=cc.misc || port.raw.sink!=cc.sink || port.src!=cc.src ||
                   !nx_display_usb::sameSm(port.raw.sm,cc.sm,screenInput || dataInput) ||
                   !(tune==port.repeater.tune) ||
                   b.alt.received!=insertion.alt.received ||
                   b.alt.pin!=insertion.alt.pin || b.alt.hpd!=insertion.alt.hpd ||
                   b.alt.irq!=insertion.alt.irq ||
                   b.port.generation!=cc.generation || status!=cc.status ||
                   b.port.sampled!=insertion.port.sampled || b.port.version!=insertion.port.version ||
                   b.pan.notices!=insertion.pan.notices ||
                   (dataInput && (b.alt.events!=insertion.alt.events ||
                      b.port.events.indications!=insertion.port.events.indications ||
                      b.port.contract.rdo!=insertion.port.contract.rdo ||
                      b.port.contract.bc!=insertion.port.contract.bc))) return false;
        last=end;
        return live();
    }
    bool live() {
        const auto now=hw.nowMs();
        if (now<last) return false;
        if (watching) {
            // Retain the immutable ring identity. The platform validates
            // the actual newer port and voltage serials on every access.
            last=now;
            if (!pulse || now<pulsed || now-pulsed>=500 || !retained() ||
                !hw.pdSinkHeld(cfg.generation,insertion,cc)) return false;
            if (independent) return kind==Link::Usb2 && wiring==Wiring::UtmiOnly;
            return pairedRoute() && hw.qmpHeld(cfg.generation,lanes,kind);
        }
        if (now-began>=1000 || !insertion.port.fresh(now)) return false;
        last=now;
        if (wiring==Wiring::InheritedPipe && !nx_pipe::port(insertion.alt,insertion.pan,insertion.port,now))
            return false;
        if (sourceInput && (!nx_otg::settled(insertion.port,now) ||
            !nx_otg::quiet(insertion.alt,insertion.pan))) return false;
        if (screenInput && !nx_display_usb::assigned(insertion.alt,insertion.pan,insertion.port,now))
            return false;
        if (dataInput && !nx_display_usb::quietData(insertion.alt,insertion.pan,insertion.port,now))
            return false;
        if (!sourceInput && !screenInput && !dataInput && wiring==Wiring::UtmiOnly &&
            !nx_qmp::idlePoweredUsb2(insertion.alt,insertion.pan,insertion.port,now)) return false;
        return retained() && hw.pdSinkHeld(cfg.generation,insertion,cc) &&
               (independent || hw.qmpHeld(cfg.generation,lanes,kind));
    }
    bool current(const nx_qmp::Route &r,Link link) {
        return !independent && link==kind && lanes==r && live();
    }
    static bool usb2Held(BoardHost &host) {
        return host.independent && host.kind==Link::Usb2 && host.live();
    }
public:
    BoardHost(Platform &platform,Mapper &owner,Mapping &s,dma::Reservation where,
              dma::Window w,const dma::Config &c,Link link,Wiring path=Wiring::Routed)
        :hw(platform),mapper(owner),stream(s),slot(where),area(w),cfg(c),kind(link),wiring(path) {}
    // The short path remains the default. A board owner can opt in only
    // before issuing a command, never on a QMP or ordinary hub survey.
    void onInput(Pulse check) {
        if (!used && wiring==Wiring::UtmiOnly && kind==Link::Usb2) pulse=check;
    }
    bool onNative(native::Service &service) {
        if (used || !pulse || switches || desktop || systemBus || !service.portal.available() ||
            service.state.active || service.state.closing || wiring!=Wiring::UtmiOnly || kind!=Link::Usb2)
            return false;
        systemBus=&service;
        return true;
    }
    bool onNativeOutlets(native::Service &bus) {
        if (!onNative(bus)) return false;
        nativePower=switches=true;
        return true;
    }
    bool onNativeDesktop(native::Service &bus,nx_dock::Service &service) {
        if (!service.available() || !onNative(bus)) return false;
        desktop=&service;
        return true;
    }
    bool onDesktop(nx_dock::Service &service) {
        if (used || !pulse || switches || wiring!=Wiring::UtmiOnly || kind!=Link::Usb2 ||
            desktop || systemBus || !service.available()) return false;
        desktop=&service;
        return true;
    }
    void externalOutlets() {
        if (!used && wiring==Wiring::UtmiOnly && kind==Link::Usb2) switches=true;
    }
    BoardHost(const BoardHost &)=delete;
    BoardHost &operator=(const BoardHost &)=delete;
    [[nodiscard]] Report run() {
        if (systemBus) return {};
        return execute([](Probe<BoardHost> &probe){return probe.run();});
    }
    // Explicit, bounded marker verification on a pure USB3 PD fixture.
    // The ordinary descriptor, companion and desktop paths never opt in.
    [[nodiscard]] Report readMarker() {
        if (used || kind!=Link::Usb3 || wiring!=Wiring::InheritedPipe ||
            pulse || desktop || switches || sourceInput || dataInput || screenInput) return {};
        return execute([&](Probe<BoardHost> &probe){
            if (!probe.pipeGrant || !pairedRoute()) return Report{};
            probe.storage=true;
            return probe.run();
        });
    }
    template<class Owner> [[nodiscard]] Report runCompanionHid(Owner &owner,Pulse check=nullptr) {
        if (used || kind!=Link::Usb3 || wiring!=Wiring::InheritedPipe ||
            pulse || switches || sourceInput || dataInput || screenInput) return {};
        return execute([&](Probe<BoardHost> &probe){
            if (check && probe.pipeGrant && pairedRoute()) {
                pulse=check;
                probe.keepInput=heartbeat;
            }
            return probe.runHid(owner);
        });
    }
    template<class Owner> [[nodiscard]] Report runDataHid(Owner &owner) {
        if (used || kind!=Link::Usb2 || wiring!=Wiring::UtmiOnly) return {};
        dataInput=true;
        return execute([&](Probe<BoardHost> &probe){return probe.runHid(owner);});
    }
    template<class Owner> [[nodiscard]] Report runScreenHid(Owner &owner) {
        if (used || kind!=Link::Usb2 || wiring!=Wiring::UtmiOnly) return {};
        screenInput=true;
        return execute([&](Probe<BoardHost> &probe){return probe.runHid(owner);});
    }
    template<class Owner> [[nodiscard]] Report runHid(Owner &owner,bool source) {
        if (used || kind!=Link::Usb2 || wiring!=Wiring::UtmiOnly) return {};
        sourceInput=source;
        return execute([&](Probe<BoardHost> &probe){return probe.runHid(owner);});
    }
private:
    template<class Check> Report execute(Check check) {
        if (used) return {};
        used=true;
        if (systemBus && (sourceInput || switches!=nativePower || !pulse ||
            kind!=Link::Usb2 || wiring!=Wiring::UtmiOnly)) return {};
        if (desktop && (!screenInput || dataInput || sourceInput || !pulse || switches ||
            kind!=Link::Usb2 || wiring!=Wiring::UtmiOnly)) return {};
        if ((kind!=Link::Usb2 && kind!=Link::Usb3) || !cfg.generation ||
            !mapped() || !sample(true) || !coreReady() || !live()) return {};
        // Keep the DP evidence for lifetime checks. Do not pass the
        // protocol's SS lane plan as an xHC resource grant.
        const auto grant=independent ? nx_qmp::Route{} : lanes;
        Probe<BoardHost> probe(*this,area,cfg,grant,cc,kind);
        probe.privateVm=bool(cfg.cbar&255u);
        if (independent) probe.highSpeed=usb2Held;
        if (wiring==Wiring::InheritedPipe) {
            uint32_t params=0;
            if (!live() || !hw.readPhysical(core+0xc14c,params) || !live() ||
                ((params&3)!=1 && (params&3)!=2)) return {};
            probe.pipeGrant=true;
            probe.inheritedPipe=!insertion.pan.notices;
            probe.maxUsb3Mbps=(params&3)==1?5000:10000;
        }
        if (independent && pulse) probe.keepInput=heartbeat;
        if (systemBus) {
            if (!probe.keepInput || !independent) return {};
            probe.systemBus=systemBus;
        }
        if (desktop) {
            if (!independent || !probe.keepInput) return {};
            probe.desktop=desktop;
        }
        if (switches) {
            if (!independent || sourceInput || kind!=Link::Usb2 || wiring!=Wiring::UtmiOnly) return {};
            probe.switches=true;
        }
        probe.directAllowed=independent && sourceInput && !screenInput &&
                            kind==Link::Usb2 && wiring==Wiring::UtmiOnly;
        auto r=check(probe);
        if (r.touched && r.halted) {
            if (!mapped()) r.result=Result::Retain;
            else if ((r.linkMbps || r.directKbps) &&
                     (!live() || !coreReady() || !(watching ? live() : sample(false)))) r.result=Result::Changed;
            if (r.result==Result::Retain || r.result==Result::Changed) {
                r.linkMbps=0; r.companionMbps=0; r.directKbps=0; r.directConfig=0; r.config={}; r.details={};
            }
        }
        return r;
    }
};
} // namespace nx_usb::xhci
