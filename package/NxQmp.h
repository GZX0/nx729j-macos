// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 QMP USB3/DP at 0x088e8000. Shared hardware, one owner.
// See Linux 6.18.66 phy-qcom-qmp-combo.c:3606,3798,4393.
#pragma once
#include "NxDpRoute.h"

namespace nx_qmp {
enum class Mode : uint8_t { None=0, Usb3=1, Dp4=2, Usb3Dp2=3 };
enum class Data : uint8_t { None, Device, Host };
struct Route {
    Mode mode=Mode::None;
    Data data=Data::None;
    bool reverse=false, source=false;
    uint32_t event=0, generation=0, status=0;
    const char *name() const {
        return mode==Mode::Usb3?"usb3":mode==Mode::Dp4?"dp4":mode==Mode::Usb3Dp2?"usb3-dp2":"none";
    }
    const char *role() const {
        return data==Data::Device?"device":data==Data::Host?"host":"none";
    }
    unsigned lanes() const { return mode==Mode::Dp4?4:mode==Mode::Usb3Dp2?2:0; }
    bool usb3() const { return mode==Mode::Usb3 || mode==Mode::Usb3Dp2; }
    bool consistent() const {
        if (!event || !generation || (!usb3() && mode!=Mode::Dp4)) return false;
        const unsigned power=(status>>16)&7, peer=status>>29;
        if (!nx_ucsi::View::stableForRouting(status) || !power || power>5 ||
            bool(status&(1u<<20))!=source) return false;
        if (lanes() && (!(status&(1u<<22)) || power!=3 || (peer!=2 && peer!=4))) return false;
        if (!(status&(1u<<21))) return lanes() && data==Data::None;
        if (peer==1) return (!source || power==3) && data==Data::Device;
        return (peer==2 || peer==4) && (source || power==3) && data==Data::Host;
    }
    bool operator==(const Route &b) const {
        return mode==b.mode && data==b.data && reverse==b.reverse && source==b.source &&
               event==b.event && generation==b.generation && status==b.status;
    }
    // This is a protocol expectation, not authority to drive the connector.
    static Route select(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                        const nx_ucsi::View &p,bool pending,uint64_t now) {
        using Pan=nx_alt::Subscription;
        if (!a.fresh(now) || pending || a.orientation>1 || !a.mux || a.mux>3 ||
            pan.state!=Pan::Listening || pan.waiting || pan.error!=Pan::None ||
            !pan.notices || pan.notices!=pan.confirmed || !p.fresh(now) ||
            !p.generation || p.error || !nx_ucsi::View::stableForRouting(p.status) || !a.confirmedBy(p.sampled,now) ||
            (p.version!=0x110 && p.version!=0x120)) return {};
        const uint32_t s=p.status;
        const bool usb=s&(1u<<21), source=s&(1u<<20);
        const Data data=!usb?Data::None:(s>>29)==1?Data::Device:Data::Host;
        Mode mode=Mode::Usb3;
        if (a.mux==1) {
            if (!usb || a.svid || a.pin || a.hpd || a.irq) return {};
        } else {
            const auto aux=nx_dp_switch::Target::select(a,pan,p,pending,now);
            if (!aux.routed()) return {};
            mode=aux.lanes==4?Mode::Dp4:Mode::Usb3Dp2;
        }
        const Route r{mode,data,bool(a.orientation),source,a.events,p.generation,s};
        return r.consistent()?r:Route{};
    }
};

// NX729J docks: Pin D (2aaa477) and Pin C (27867a2) retain an assignment
// at HPD low. D+/D- are independent of both lane plans. Recheck a fresh
// acknowledged assignment, not the last observed wire packet.
// It never authorizes changing PIPE, QMP, AUX, VBUS, PD or a power rail.
inline bool idlePoweredUsb2(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                           const nx_ucsi::View &p,uint64_t now) {
    using Pan=nx_alt::Subscription;
    if (!p.fresh(now) || !p.generation || p.error || (p.version!=0x110 && p.version!=0x120) ||
        pan.state!=Pan::Listening || pan.error!=Pan::None || pan.waiting ||
        pan.notices!=pan.confirmed || !a.listening || a.problem!=nx_alt::Sample::None ||
        a.hpd || a.irq || a.irqChain || a.irqSince) return false;
    if (!pan.notices)
        return (p.status==0x402b0000 || p.status==0x802b0000) &&
               !a.events && !a.received && a.orientation==2 && !a.mux && !a.svid && !a.pin;
    const bool four=a.mux==2 && a.pin==3, two=a.mux==3 && a.pin==4;
    if (p.status!=0x406b0000 || (!four && !two) || a.svid!=0xff01 ||
        !a.received || a.received>=p.sampled) return false;
    const auto r=Route::select(a,pan,p,false,now);
    return r.mode==(four ? Mode::Dp4 : Mode::Usb3Dp2) && r.data==Data::Host && !r.source && r.consistent();
}

// Reconcile independently sampled CC termination with a bracketed UCSI
// generation. Reject VCONN overcurrent, unsettled CC, absent VBUS,
// a stale power direction or the opposite plug orientation. MISC[7] was
// also high with an open port and in the valid 0xab PC trace. The owner
// must check moisture, safe voltage, PHY resources and exclusivity separately.
struct Contact {
    uint32_t generation=0, status=0;
    uint8_t misc=0, sink=0, src=0, sm=0;
    bool valid=false;
    // D+/D- diagnostics use the same physical checks without inventing a
    // lane assignment. A hardware grant still needs a consistent Route.
    bool matchesAttachment(uint32_t gen, uint32_t word, bool reverse) const {
        if (!valid || !gen || generation!=gen || status!=word ||
            (misc&0x3du)!=0x29 || !sm || (sm&0xc0) ||
            bool(misc&2)!=reverse || bool(misc&64)!=bool(status&(1u<<20))) return false;
        const unsigned rd=src&~0x20u, supply=(status>>16)&7;
        if (status&(1u<<20)) return !sink && (rd==4 || rd==8);
        if (src || (sink!=2 && sink!=4 && sink!=8)) return false;
        return (supply!=4 || sink==4) && (supply!=5 || sink==2);
    }
    bool matches(const Route &r) const {
        return r.consistent() && matchesAttachment(r.generation,r.status,r.reverse);
    }
};

// Owned by a single serialized board operation. The grant cannot be
// inferred from a sysctl string. Every live check revalidates generation,
// orientation, PHY ownership, rails, resets, controller quiescence and
// isolation from the display engine. It may never initiate a power change.
struct Grant {
    Route route{};
    Contact cc{};
    bool (*current)(const Grant &)=nullptr;
    bool valid() const {
        return current && (route.usb3() || route.mode==Mode::Dp4) &&
               cc.matches(route) && current(*this);
    }
    bool device() const {
        return route.mode==Mode::Usb3 && route.data==Data::Device && valid();
    }
};

enum class Result { Ready, Invalid, Lost, Access, Mismatch, Clock, Timeout };
struct Snapshot {
    unsigned writes=0;
    uint32_t pcs=UINT32_MAX;
    bool pipe=false;
    Result result=Result::Invalid;
};

// Called only after cold reset with AUX and COM_AUX stable and both PHY
// clients quiesced. A failed write leaves the owner holding the block for
// recovery. Do not attempt a second lane switch, reset or power vote here.
// Bus includes a full barrier after each register write. pipe() selects
// the external pipe and starts its branch. Check running after PCS starts.
namespace detail {
template<class Bus, class Current, class Entry, size_t N>
Snapshot sequence(Bus &io,Mode mode,bool reverse,Current current,const Entry (&seq)[N]) {
    static_assert(N==165,"recheck QMP tables against the NX729J vendor DT");
    Snapshot out{};
    const bool usb=mode==Mode::Usb3 || mode==Mode::Usb3Dp2;
    if ((!usb && mode!=Mode::Dp4) || !current()) return out;
    // Pinned table, USB subregions only. Never write DP registers through
    // this table or start the PCS before the reference source is stable.
    unsigned split=0;
    for (size_t i=0;i<N;++i) {
        const unsigned reg=seq[i].offset;
        if ((reg&3) || reg<0x1000 || reg>=0x2000 ||
            (reg>=0x1a00 && reg<0x1c90) || (reg>=0x1e00 && reg<0x1f00)) return out;
        if (reg<0x1200) {
            if (i!=split) return out;
            ++split;
        }
    }
    if (split!=48) return out;
    auto live=[&]() {
        if (current()) return true;
        out.result=Result::Lost;
        return false;
    };
    auto read=[&](unsigned off,uint32_t &v) {
        if (!live()) return false;
        if (!io.read(off,v) || v==UINT32_MAX) {out.result=Result::Access; return false;}
        return live();
    };
    auto write=[&](unsigned off,uint32_t v) {
        if (!live()) return false;
        ++out.writes;
        if (!io.write(off,v)) {out.result=Result::Access; return false;}
        return live();
    };
    auto update=[&](unsigned off,uint32_t mask,uint32_t v) {
        uint32_t before=0,after=0;
        if (!read(off,before) || !write(off,(before&~mask)|v) || !read(off,after)) return false;
        if ((after&mask)==v) return true;
        out.result=Result::Mismatch;
        return false;
    };
    const unsigned hold=mode==Mode::Usb3?3:mode==Mode::Dp4?12:0;
    // Common power, hold both, select orientation and lane mode, then
    // release only the clients selected by the current pin assignment.
    if (!update(8,1,1) || !update(0x1c,15,15) ||
        !update(0x10,3,reverse?3:2) || !update(0,3,unsigned(mode)) ||
        !update(0x1c,15,hold) || !update(0xc,3,0) || !update(4,1,0) ||
        !update(0x1c40,1,1)) return out;
    if (usb) {
        for (unsigned i=0;i<split;++i)
            if (!write(seq[i].offset,seq[i].value)) return out;
        if (!live()) return out;
        if (!io.pipe()) {out.result=Result::Clock; return out;}
        out.pipe=true;
        for (unsigned i=split;i<N;++i)
            if (!write(seq[i].offset,seq[i].value)) return out;
        if (!update(0x1c00,1,0) || !update(0x1c44,3,3)) return out;
        for (unsigned i=0;;++i) {
            if (!read(0x1c14,out.pcs)) return out;
            if (!(out.pcs&64)) break;
            if (i==50) {out.result=Result::Timeout; return out;}
            io.delayUs(200);
        }
        if (!live()) return out;
        if (!io.pipeReady()) {out.result=Result::Clock; return out;}
    }
    // Do not hand out a live path following a concurrent reorientation.
    uint32_t direction=0,reset=0,observed=0;
    if (!read(0x10,direction) || !read(0x1c,reset) || !read(0,observed)) return out;
    if ((direction&3)!=(reverse?3u:2u) || (reset&15)!=hold || (observed&3)!=unsigned(mode)) {
        out.result=Result::Mismatch; return out;
    }
    out.result=Result::Ready;
    return out;
}
} // namespace detail
template<class Bus, class Entry, size_t N>
Snapshot start(Bus &io,const Grant &g,const Entry (&seq)[N]) {
    const auto expected=g.route;
    return detail::sequence(io,expected.mode,expected.reverse,
                            [&]() {return g.route==expected && g.valid();},seq);
}
} // namespace nx_qmp

// Admission to the read-only PIPE check. This is not a hardware grant.
namespace nx_pipe {
using Pan=nx_alt::Subscription;
// Shared by a fresh launch and a continuing USB-only contract. It
// deliberately grants no lanes and checks no historical ALT sample.
inline bool dockState(const Pan::View &pan,const nx_ucsi::View &p,uint64_t now) {
    const auto &e=p.events;
    const auto &d=p.contract;
    if (!p.fresh(now) || !p.sampled || p.version!=0x110 || p.error ||
        (p.status!=0x402b0000 && p.status!=0x802b0000) ||
        p.trace.cci!=0x20000000 || !e.basic || !e.enabled || e.connectors!=1 ||
        !e.capGen || e.capGen>=p.generation || e.lastGen>=p.generation ||
        e.indications!=e.confirmed || e.indications==UINT32_MAX ||
        (e.indications && (!e.lastGen || (e.lastStatus&0xffff8000u)!=p.status)) ||
        (!e.indications && (e.lastGen || e.lastStatus)) ||
        d.generation!=p.generation || !((d.rdo>>28)&7) || (d.rdo>>31) ||
        !(d.rdo&(1u<<25)) || d.bc>3 ||
        pan.state!=Pan::Listening || pan.waiting || pan.error ||
        pan.notices!=pan.confirmed || pan.notices==UINT32_MAX) return false;
    return true;
}
inline bool port(const nx_alt::Sample &a,const Pan::View &pan,
                 const nx_ucsi::View &p,uint64_t now) {
    if (!dockState(pan,p,now)) return false;
    if (!pan.notices) return a.listening && !a.events && !a.received && !a.irqChain && !a.irqSince &&
        a.problem==nx_alt::Sample::None && a.orientation==2 && !a.mux && !a.svid && !a.pin && !a.hpd && !a.irq;
    const auto r=nx_qmp::Route::select(a,pan,p,false,now);
    return r.mode==nx_qmp::Mode::Usb3 && r.data==nx_qmp::Data::Host &&
           !r.source && !a.irqChain && !a.irqSince;
}

} // namespace nx_pipe
