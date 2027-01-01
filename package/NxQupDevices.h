// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 overlay 14, KFCheems fcd37871. AP polling only. No GPIO,
// reset, supply, IRQ, pad or DMA programming. Existing pinmux required.
#pragma once
#include "NxAccessoryBus.h"
#include "NxQupCheck.h"
#include "NxBatteryState.h"
#include "NxTriggerRail.h"

namespace nx_qup {
using Target=nx_accessory::Target;
constexpr unsigned firstRead=loop+1, lastRead=firstRead+unsigned(Target::Amplifiers);
constexpr bool readsDevice(unsigned q) { return q>=firstRead && q<=lastRead; }
constexpr Target whichTarget(unsigned q) { return Target(q-firstRead); }
constexpr unsigned prerequisite(unsigned q) {
    return q==loop?1:readsDevice(q)?nx_accessory::bus(whichTarget(q))+2:0;
}
static_assert(prerequisite(7)==2 && prerequisite(8)==3 && prerequisite(9)==4 &&
              prerequisite(10)==5 && prerequisite(11)==4);
constexpr unsigned resetPins[]={60,61,121,123};
constexpr unsigned resetMask(Target t) {
    return t==Target::LeftMotor?2u:(t==Target::RightMotor || t==Target::Amplifiers)?13u:0;
}
// AW86927 is active-low. In tfa98xx_i2c_probe the A17 reset-polarity=1
// is the *assert* level. The two TFA resets are released low. Never pulse
// a pin to force a response. Also observe the other clients of Hub 4.
constexpr bool resetReady(Target t,unsigned driving,unsigned level) {
    const unsigned mask=resetMask(t);
    if ((driving&mask)!=mask) return false;
    if (nx_accessory::trigger(t)) return true;
    if (t==Target::Amplifiers) return !(level&12);
    return (level&(t==Target::LeftMotor?2u:1u))!=0;
}
constexpr bool outputPin(unsigned v) {
    return (v&~0x39c3u)==0x200u && (!(v&0x1800) || (v&0x1800)==0x1800) &&
           (!(v&0x2000) || (v&3)==3);
}
inline bool packReady(const nx_battery::Reading &b,uint64_t now) {
    return b.sampledMs && b.completedMs>=b.sampledMs && b.completedMs<=now &&
           now-b.sampledMs<20000 && b.publishable() && b.percent>=10 &&
           b.uv>=6400000 && b.uv<=9000000 && b.deciC>=50 && b.deciC<=420;
}
struct Setting { unsigned reg,value; };
constexpr Setting timing[]={
    {GENI_TX_PACK0,0x7f8fe},{GENI_TX_PACK1,0xffefe},
    {GENI_RX_PACK0,0x7f8fe},{GENI_RX_PACK1,0xffefe},
    {GENI_SCL_COUNTERS,(7u<<20)|(10u<<10)|24u},{GENI_CLK_CFG,0x21}
};
constexpr unsigned timingCount=sizeof timing/sizeof *timing;

// A second, independent restriction at the MMIO boundary. Even if a
// caller incorrectly passes a different index or address, it cannot
// issue a word write to a peripheral. Only one register index fits.
constexpr bool permitted(Target t,unsigned reg,unsigned v) {
    if (unsigned(t)>unsigned(Target::Amplifiers)) return false;
    const bool sar=nx_accessory::trigger(t),amp=t==Target::Amplifiers;
    switch (reg) {
        case GENI_TX_LEN: return !v || v==(sar?2u:1u);
        case GENI_RX_LEN: return !v || (sar?v==4:amp?v==2:v==1 || v==2);
        case GENI_TX_WATERMARK: return v<=1;
        case GENI_M_CMD_CTRL:
            return t==Target::LeftTrigger && (v==GENI_CMD_CTRL_CANCEL || v==GENI_CMD_CTRL_ABORT);
        case GENI_M_IRQ_CLEAR:
            return v && !(v&~(GENI_M_CMD_DONE|GENI_M_TX_WATERMARK|GENI_M_RX_WATERMARK|GENI_M_RX_LAST|
                              (t==Target::LeftTrigger?GENI_M_CMD_CANCEL|GENI_M_CMD_ABORT:0u)));
        case GENI_TX_FIFO: // first byte on the wire at bit 0
            return sar?(v==0xff || v==0x1a || v==0x181a || v==0x801a || v==0x841a):
                   amp?v==3:v==0x57 || v==0x3f;
        case GENI_M_CMD0: {
            const unsigned addr=(v>>9)&127;
            if (addr!=nx_accessory::route(t).address && !(amp && addr==0x35)) return false;
            return v==((GENI_OP_WRITE<<27)|(addr<<9)|GENI_STOP_STRETCH) ||
                   v==((GENI_OP_READ<<27)|(addr<<9));
        }
        default:
            for (const auto &f:timing) if (f.reg==reg) return !v || v==f.value;
            return false;
    }
}

// The selected branch, GPIO pair, interrupt reservation and wrapper are
// held by a single worker. No Linux ICC driver or memory client exists
// here. Prove continuous AP access to wrapper and engine on the voted
// AHB path; do not infer a memory vote from a cached clock snapshot.
template<class IO> class DeviceIO {
    using R=Report;
    using Rail=nx_trigger::Rail;
    using Lease=nx_accessory::Lease;
    IO &io;
    const Port &p;
    R &r;
    const Target target;
    const unsigned bus;
    Clock<IO> *owner=nullptr;
    uint64_t key=0, start=0, last=0;
    uint32_t pins[4]{};
    unsigned prior[timingCount]{};
    nx_battery::Reading pack{};
    Rail rail{};
    bool revoked=false, written=false;

    bool power(bool first) {
        nx_battery::Reading b{};
        const auto now=io.pack(b);
        if (!packReady(b,now) || (!first && (pack.usb!=b.usb || pack.sampledMs!=b.sampledMs ||
            pack.completedMs!=b.completedMs || pack.uv!=b.uv || pack.deciC!=b.deciC))) return false;
        pack=b;
        // Only the two SAR endpoints specify an external regulator.
        // For fixed-supply endpoints the pack/awake test is just an
        // admission guard, never a claim that an IC will answer.
        if (!nx_accessory::trigger(target)) return true;
        Rail observed{};
        const bool valid=io.rail(observed);
        r.device.rail=unsigned(observed.state);
        r.device.millivolts=observed.applied;
        if (!valid || !observed.live() || (!first && !rail.same(observed))) return false;
        rail=observed;
        return true;
    }
    bool reset(bool first) {
        unsigned levels=0,driving=0;
        for (unsigned i=0;i<4;++i) {
            const unsigned bit=1u<<i;
            if (!(resetMask(target)&bit)) continue;
            const unsigned v=io.reset(i,0);
            if (v==UINT32_MAX || (!first && pins[i]!=v)) return false;
            pins[i]=v;
            if (!outputPin(v)) continue;
            const unsigned sense=io.reset(i,4);
            if ((sense&~3u) || io.reset(i,0)!=v) return false;
            driving|=bit;
            if (sense&2) levels|=bit;
        }
        if (!first && (levels!=r.device.resets || driving!=r.device.driving)) return false;
        r.device.resets=levels; r.device.driving=driving;
        return resetReady(target,driving,levels);
    }
    bool path() {
        const auto now=io.nowUs();
        if (revoked || now<last || now-start>=50000 || !key || owner->ticket()!=key ||
            !owner->holds() || !reset(false) || io.wrapper()!=r.version || !io.live()) {
            revoked=true;
            return false;
        }
        last=now;
        return true;
    }
    bool check(unsigned reg,unsigned value) {
        unsigned seen=0;
        if (!path() || !io.read(reg,seen) || seen==UINT32_MAX) { revoked=true; return false; }
        return seen==value;
    }
    bool quiescent() {
        unsigned status=0,lines=0;
        if (!path() || !io.read(GENI_STATUS,status) || !io.read(0x908,lines) ||
            lines==UINT32_MAX || status==UINT32_MAX) { revoked=true; return false; }
        r.device.lines=lines&3;
        constexpr unsigned zero[]={0x7c,GENI_BYTE_GRAN,GENI_DMA_MODE,0xe18,GENI_SE_IRQ_EN,
            GENI_M_IRQ_EN,0x644,GENI_M_IRQ_STATUS,0x640,GENI_TX_FIFO_STATUS,GENI_RX_FIFO_STATUS,
            GENI_TX_WATERMARK,GENI_TX_LEN,GENI_RX_LEN};
        if ((status&0x1001) || (lines&3)!=3) return false;
        for (auto reg:zero) if (!check(reg,0)) return false;
        return check(GENI_FW_REVISION,r.firmware);
    }
    bool prepare(bool &clean) {
        // Only fill zero fields or retain the reviewed 400 kHz profile.
        // A live 1 MHz handoff is not ours to retime.
        for (unsigned i=0;i<timingCount;++i) {
            if (!path() || !io.read(timing[i].reg,prior[i]) || prior[i]==UINT32_MAX) {
                revoked=true; return false;
            }
            if (prior[i] && prior[i]!=timing[i].value) return false;
        }
        if (!quiescent()) return false;
        for (unsigned i=0;i<timingCount;++i) {
            const auto &s=timing[i];
            if (!check(s.reg,prior[i])) return false;
            if (s.value!=prior[i]) {
                clean=false;
                if (!write(s.reg,s.value) || !check(s.reg,s.value)) return false;
            }
        }
        return quiescent();
    }
    bool restore() {
        if (!quiescent()) return false;
        for (unsigned i=timingCount;i;--i) {
            const auto &s=timing[i-1];
            if (!check(s.reg,s.value)) return false;
            if (s.value!=prior[i-1] && (!write(s.reg,prior[i-1]) || !check(s.reg,prior[i-1])))
                return false;
        }
        return quiescent();
    }
public:
    DeviceIO(IO &hw,const Port &port,R &out,Target t):io(hw),p(port),r(out),target(t),bus(nx_accessory::bus(t)) {}
    bool holds(uint64_t id,Target t) { return id==key && t==target && path(); }
    bool read(unsigned reg,unsigned &value) {
        if (!io.read(reg,value) || (value==UINT32_MAX && reg!=GENI_RX_FIFO)) {
            revoked=true;
            return false;
        }
        return true;
    }
    bool write(unsigned reg,unsigned value) {
        if (!permitted(target,reg,value) || !path()) return false;
        ++r.writes;
        written=true;
        if (!io.write(reg,value)) { revoked=true; return false; }
        io.fence();
        return true;
    }
    void fence() { io.fence(); }
    uint64_t nowUs() { return io.nowUs(); }
    void waitUs(unsigned us) { io.delay(us); }
    void run(Clock<IO> &clock,bool &clean) {
        owner=&clock; key=owner->ticket();
        auto &d=r.device;
        Lease grant{};
        r.step=R::Wiring;
        if (bus>=4 || p.engine!=nx_accessory::route(target).controller || p.id!=32+nx_accessory::irq[bus] ||
            !owner->capture(bus,grant.pads)) { r.fail(R::Conflict); return; }
        d.mux=grant.pads.mux(); d.gates=grant.pads.gates();
        r.step=R::Supply;
        if (!io.live() || !power(true)) { r.fail(R::Denied); return; }
        r.step=R::Reset;
        if (!io.openResets(resetMask(target)) || !reset(true)) { r.fail(R::Denied); return; }
        r.step=R::Wiring;
        if (!(d.mux&d.gates&(1u<<bus)) || r.hz!=19200000) { r.fail(R::Mux); return; }
        start=last=io.nowUs();
        if (!quiescent()) { clean=!revoked; r.fail(R::Busy); return; }
        r.step=R::Timing;
        if (!prepare(clean)) { clean=!revoked && !written; r.fail(R::Config); return; }
        clean=false;
        grant.target=target; grant.generation=key; grant.spi=p.id-32;
        grant.device=nx_accessory::route(target);
        grant.sourceHz=r.hz; grant.clockHz=r.hz/2/24; grant.l9bUv=rail.applied*1000;
        grant.rtl=p.hub();
        grant.exclusive=key && (r.taken&p.bit) && (r.initial&p.bit)==0;
        grant.pinsHeld=bool(d.mux&(1u<<bus)); grant.clockHeld=bool(d.gates&(1u<<bus));
        grant.irqMaskedReserved=owner->ticket()==key && !r.irq;
        grant.noDma=!r.dma && r.protocol==3;
        grant.wrapperHeld=path();
        grant.interconnectHeld=grant.wrapperHeld && grant.clockHeld && check(0xe1c,0);
        grant.powerStable=pack.publishable() && (!nx_accessory::trigger(target) || rail.live());
        grant.resetsReleased=resetReady(target,d.driving,d.resets);
        grant.peersParked=grant.exclusive && !r.activity && !r.irq && !r.dma;
        grant.se8AlternatesDetached=!bus && grant.noDma && grant.peersParked;
        grant.readOnlyAuthorized=r.request==firstRead+unsigned(target);
        grant.configured=grant.interconnectHeld && quiescent();
        r.step=R::Sample;
        nx_accessory::Probe<DeviceIO> probe(*this);
        const auto a=probe.run(grant);
        d.error=unsigned(a.error); d.transfers=a.transfers; d.touched=a.touched; d.retired=a.retired;
        if (a.ownerRequired() || revoked || !path() || !restore()) {
            r.fail(R::Quarantine); return;
        }
        clean=true;
        if (!a.usable()) { r.fail(R::Rejected); return; }
        r.step=R::Recheck;
        if (!path() || !power(false) || !path()) { r.fail(R::Unstable); return; }
        if (nx_accessory::trigger(target)) {
            d.chip=nx_game::Shoulder::chip;
            d.state=a.shoulder.stage;
        } else if (nx_accessory::haptic(target)) {
            d.chip=a.motorId;
            d.state=a.motorState;
        } else d.chip=(unsigned(a.revision[0])<<16)|a.revision[1];
    }
};
template<class IO> Report readDevice(IO &hw,unsigned request) {
    Report r{};
    r.request=request;
    if (!readsDevice(request)) { r.fail(Report::Denied); return r; }
    const auto &p=ports[prerequisite(request)-1];
    DeviceIO<IO> reader(hw,p,r,whichTarget(request));
    Check<IO> check(hw,p,r);
    check.device(reader);
    return r;
}
} // namespace nx_qup
