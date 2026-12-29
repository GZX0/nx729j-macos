// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single-use, polled USB2 or USB3 hub identity check. No XNU hook, regulator writes,
// mode switch, SetConfiguration, downstream port power or driver binding.
// This object is intentionally independent of the gadget and AppleUSBXHCI.
#pragma once
#include "NxXhci.h"
#include "NxQmp.h"

namespace nx_usb::xhci {
enum class Result {
    Refused, Geometry, Busy, Access, Changed, Timeout, Controller, Port, Overcurrent,
    Speed, Completion, Unexpected, Address, Descriptor, OtherDevice, Hub, Retain
};
enum class Step { Lease, Capabilities, Stopped, Setup, Start, Port, Test, Enable, Address, Read,
                  ConfigHeader, ConfigBody, Disable };
struct Report {
    Result result=Result::Refused;
    Step step=Step::Lease;
    bool touched=false, halted=false;
    unsigned completions=0, linkMbps=0;
    HubConfig config{};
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

    bool fail(Result why) { r.result=why; return false; }
    bool owned() { return io.owned(w,plan); }
    bool live() { return (owned() && io.current(route,link) && owned()) || fail(Result::Changed); }
    bool get(unsigned reg, uint32_t &word) {
        if (!live()) return false;
        if (!region(reg,4) || !io.load32(reg,word) || word==UINT32_MAX) return fail(Result::Access);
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
    // DWC3 integration writes upper before lower with ordered MMIO, like
    // QcomDwc3. All device-visible pointers have a zero upper half.
    bool pair(unsigned reg, uint32_t low, uint32_t readMask=UINT32_MAX) {
        if (!set(reg+4,0)) return false;
        io.fence();
        return set(reg,low) && same(reg,low&readMask,readMask) && same(reg+4,0);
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
        if (!stopped() || !set(op+0x38,1) || !same(op+0x38,1) ||
            !pair(op+0x30,iova(dcbaa)) || !commandRing() ||
            !set(ir+8,1) || !same(ir+8,1) || !pair(ir+24,iova(events)) ||
            !pair(ir+16,iova(erst)) || !same(ir,0,3)) return false;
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
            if (connected && (link==Link::Usb2 || (s&0x1f2)==2)) break;
            if (ms==150 || (s&((1u<<31)|reset))) return fail(Result::Port);
            if (!delay(1000)) return false;
        }
        if (!port(s,true)) return false;
        if (link==Link::Usb3) {
            // A trained SuperSpeed link has already completed reset and
            // reached U0. Never issue the USB2 PR or a USB3 warm reset.
            if ((s&0x1f2)!=2 || (s&((1u<<31)|(1u<<19)|prc))) return fail(Result::Port);
            speed=(s>>10)&15;
            if (!(caps.speeds&(1u<<speed))) return fail(Result::Speed);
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
            if ((s&0x1e2)!=2 || (s&0x3c00)!=0xc00) return fail(Result::Speed);
            speed=3; ready=true;
            if (!set(reg,(s&keep)|prc) || !delay(10000) || !health() || !port(s)) return false;
            return !(s&prc) || fail(Result::Port);
        }
        return fail(Result::Timeout);
    }

    bool waitEvent(unsigned trb, unsigned slot, bool transfer) {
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
                    (c&0xffffff) || (transfer && (((d>>16)&31)!=1 || (d&4))))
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
    bool submit(unsigned offset, bool transfer, unsigned slot) {
        uint32_t s=0;
        if (!health() || !port(s)) return false;
        io.fence();
        mem.p[offset+12]|=1;
        io.fence();
        if (!set(caps.door+(transfer?4:0),transfer?1:0)) return false;
        return waitEvent(offset+(transfer?32:0),slot,transfer);
    }
    bool command(Step step, unsigned type, unsigned slot, unsigned arg=0, unsigned extra=0) {
        r.step=step;
        if (!live()) return false;
        if (cmd>=4) return fail(Result::Unexpected);
        const unsigned off=commands+16*cmd++;
        mem.trb(off,arg,0,0,(type<<10)|extra);
        return submit(off,false,slot);
    }
    bool descriptor(Step step, unsigned index, unsigned bytes, uint8_t *copy=nullptr) {
        r.step=step;
        if (!live()) return false;
        if (!mem.request(index,bytes)) return fail(Result::Descriptor);
        if (!submit(Area::setup(index),true,1)) return false;
        io.fence();
        if (copy) for (unsigned i=0;i<bytes;++i) copy[i]=mem.p[buffer+i];
        return live();
    }
    bool inspect() {
        // The live stream grant must cover this exact Wire S1 layout, not
        // merely a matching SID or the presence of plausible tables.
        if (!contact.matches(route) || route.data!=nx_qmp::Data::Host ||
            (link==Link::Usb3 && !route.usb3()) ||
            !plan.generation || (link!=Link::Usb2 && link!=Link::Usb3) ||
            plan.tcr!=0x803020 || plan.tcr2!=0x38001 || plan.mair!=0xff44 ||
            plan.sctlr!=0xc01027 || plan.cbar!=0x1f300 || plan.cba2r!=1 ||
            !owned() || !io.current(route,link) ||
            !dma::detail::walkWireTables(io,w,plan,plan.ttbr0) || !owned()) return false;
        r.step=Step::Capabilities;
        r.result=Result::Geometry;
        if (!identify([&](unsigned reg,uint32_t &v){return get(reg,v);},caps)) return false;
        root=link==Link::Usb3?caps.usb3:caps.usb2;
        if (!root) return false;
        const unsigned slotType=link==Link::Usb3?caps.ssSlot:caps.hsSlot;
        r.step=Step::Stopped;
        if (!stopped() || !start() || !preparePort() ||
            !command(Step::Test,23,0) || !command(Step::Enable,9,1,0,slotType<<16)) return false;
        mem.address(caps,root,speed);
        if (!command(Step::Address,11,1,iova(inCtx),1u<<24)) return false;
        io.fence();
        if (!mem.addressed(caps,root,speed)) return fail(Result::Address);
        if (!delay(2000) || !descriptor(Step::Read,0,18)) return false;
        bool hub=false;
        unsigned protocol=0;
        if (!mem.device(speed,hub,protocol)) return fail(Result::Descriptor);
        HubConfig config{};
        if (hub) {
            uint8_t header[HubConfig::headerBytes]{}, body[HubConfig::maxBytes]{};
            if (!descriptor(Step::ConfigHeader,1,sizeof header,header)) return false;
            const unsigned bytes=HubConfig::size(header,speed,protocol);
            if (!bytes || bytes>sizeof body) return fail(Result::Descriptor);
            if (!descriptor(Step::ConfigBody,2,bytes,body)) return false;
            if (!HubConfig::parse(header,body,bytes,speed,protocol,config)) return fail(Result::Descriptor);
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
    Report run() {
        if (used) return {};
        used=true;
        const bool done=inspect();
        if (r.touched) {
            r.halted=stop();
            if (!r.halted) r.result=Result::Retain;
            else if (done && live()) r.linkMbps=mbps(speed);
        }
        if (!r.linkMbps) r.config={};
        return r;
    }
};
} // namespace nx_usb::xhci
