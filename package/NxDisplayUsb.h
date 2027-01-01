// SPDX-License-Identifier: BSD-2-Clause-Patent
// Powered USB-C displays. Keep passive observations separate from the
// D+/D- checks for a bounded boot-HID trial. Neither grants power or lanes.
#pragma once
#include "NxQmp.h"
#include "NxUsbSense.h"

namespace nx_display_usb {
// On fbbecf0 the first registered GET acknowledges the insertion and
// withdraws the earlier PAN (CCI 20000002). A *different*, clean GET can
// identify the data partner without learning HPD or the lane assignment.
// Do not replay the withdrawn event, even when it is only a few ms old.
constexpr uint32_t partner=0x406b0000u;
// Compare *completed*, independently validated observations only. Never
// use this for a partial SM pair, an OTG source or the SuperSpeed path.
inline bool sameSm(unsigned a,unsigned b,bool display) {
    return display ? nx_usb::sense_detail::displaySm(a) && nx_usb::sense_detail::displaySm(b) : a==b;
}
// A DP Attention carries an IRQ event, not a low HPD level. Only
// the display owner may inspect one, after its ACK and a *later*
// complete GET. Reject continuous churn and old IRQ chains. The same
// event must survive two supply measurements and the whole AUX access.
inline bool attention(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                      const nx_ucsi::View &p,uint64_t now) {
    return (a.irq || a.irqChain) && a.irq<=1 && a.hpd==1 && a.svid==0xff01 &&
        ((a.mux==2 && a.pin==3) || (a.mux==3 && a.pin==4)) &&
        a.orientation<=1 && a.fresh(now) && a.received &&
        a.events && a.events!=UINT32_MAX && a.events==pan.notices &&
        a.received<p.sampled && p.sampled-a.received>=80 &&
        (a.irqChain ? a.irqSince && a.irqSince<a.received &&
           now-a.irqSince<nx_alt::Sample::freshnessMs : !a.irqSince);
}
inline bool port(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                 const nx_ucsi::View &p,uint64_t now,bool aux=false) {
    using Pan=nx_alt::Subscription;
    const auto &e=p.events;
    return p.fresh(now) && p.sampled && p.status==partner && !p.error && p.version==0x110 &&
        p.trace.cci==0x20000000 && e.basic && e.enabled && e.connectors==1 &&
        e.indications && e.indications==e.confirmed && e.capGen && e.capGen<=e.lastGen &&
        e.lastGen<p.generation && (e.lastStatus&0xffff8000u)==partner &&
        p.contract.generation==p.generation && p.contract.rdo && p.contract.bc<=3 &&
        pan.state==Pan::Listening && !pan.error && !pan.waiting && pan.notices &&
        pan.notices==pan.confirmed && a.listening && a.events && a.received &&
        a.received<p.sampled && ((!a.irq && !a.irqChain && !a.irqSince) ||
        (aux && attention(a,pan,p,now))) &&
        (a.problem==nx_alt::Sample::Change || a.problem==nx_alt::Sample::None);
}

template<class Evidence, class Status>
inline bool contact(const Evidence &a,const Status &cc,const Evidence &b,uint64_t now,bool aux=false) {
    const auto &x=a.port;
    const auto &y=b.port;
    if (a.pending || b.pending || !port(a.alt,a.pan,x,now,aux) || !port(b.alt,b.pan,y,now,aux) ||
        a.alt.irq!=b.alt.irq || a.alt.irqChain!=b.alt.irqChain || a.alt.irqSince!=b.alt.irqSince ||
        x.generation!=y.generation || x.sampled!=y.sampled ||
        x.contract.rdo!=y.contract.rdo || x.contract.bc!=y.contract.bc ||
        x.events.indications!=y.events.indications || x.events.lastGen!=y.events.lastGen ||
        x.events.lastStatus!=y.events.lastStatus || x.events.capGen!=y.events.capGen ||
        a.pan.notices!=b.pan.notices || a.alt.events!=b.alt.events ||
        a.alt.received!=b.alt.received || a.alt.problem!=b.alt.problem ||
        a.alt.hpd!=b.alt.hpd || a.alt.orientation!=b.alt.orientation ||
        a.alt.mux!=b.alt.mux || a.alt.pin!=b.alt.pin || a.alt.svid!=b.alt.svid ||
        !cc.directionMatches() || cc.raw.state!=2 || cc.failedApid>=0 ||
        cc.failedPpid || cc.failedStatus || cc.src || cc.raw.sink!=2 || !nx_usb::sense_detail::displaySm(cc.raw.sm) ||
        cc.raw.misc!=(cc.pin11?0xabu:0xa9u)) return false;
    return cc.contact().matchesAttachment(y.generation,partner,cc.pin11==1);
}

// Never infer a usable D+/D- pair from HPD alone. Require the exact PD
// partner, explicit USB capability, a still valid, ACKed Pin C event and
// a later, settled GET. IRQs and HPD edges revoke this test immediately.
// No use of the RX history, even if the last message looks identical.
inline bool pinC(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                 const nx_ucsi::View &p,uint64_t now,bool aux=false) {
    if (!port(a,pan,p,now,aux) || a.problem!=nx_alt::Sample::None ||
        a.mux!=2 || a.pin!=3 || a.hpd!=1 || a.svid!=0xff01) return false;
    const auto route=nx_qmp::Route::select(a,pan,p,false,now);
    return route.consistent() && route.mode==nx_qmp::Mode::Dp4 &&
           route.data==nx_qmp::Data::Host && !route.source;
}

// USB Type-C dedicates D+/D- independently of DP pin assignment. On a
// quiet monitor GET_CONNECTOR_STATUS does not retrigger HPD. For this
// separate entry use two fresh, confirmed UCSI snapshots and real CC/PMIC
// readings. The last PAN is a change detector only, never a source of
// polarity, HPD, lane ownership or routing. Require the entire quiet
// interval to precede the first GET. No operation on QMP is permitted.
inline bool dataPartner(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                        const nx_ucsi::View &p,uint64_t now) {
    return port(a,pan,p,now) && a.problem==nx_alt::Sample::None &&
        p.events.indications!=UINT32_MAX && p.events.lastGen && p.events.capGen &&
        p.contract.rdo!=UINT32_MAX && ((p.contract.rdo>>28)&7u) &&
        !(p.contract.rdo&0x80000000u) && (p.contract.rdo&(1u<<25)) &&
        p.generation!=UINT32_MAX && pan.notices!=UINT32_MAX;
}
// A two-lane DP dock (Pin D) also retains D+/D-. Never hand the shared
// pair of high-speed lanes to the USB controller here. For display,
// the dedicated owner must prove a parked USB PCS and idle PIPE.
inline bool assigned(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                     const nx_ucsi::View &p,uint64_t now,bool aux=false) {
    if (aux) {
        if (!port(a,pan,p,now,true) || a.problem!=nx_alt::Sample::None ||
            !((p.contract.rdo>>28)&7u) || (p.contract.rdo>>31) || !(p.contract.rdo&(1u<<25))) return false;
    } else if (!dataPartner(a,pan,p,now)) return false;
    if (a.mux==2) return pinC(a,pan,p,now,aux);
    if (a.mux!=3 || a.pin!=4 || a.hpd!=1 || a.svid!=0xff01) return false;
    const auto route=nx_qmp::Route::select(a,pan,p,false,now);
    return route.consistent() && route.mode==nx_qmp::Mode::Usb3Dp2 &&
           route.data==nx_qmp::Data::Host && !route.source;
}

template<class Evidence,class Status>
inline bool inputContact(const Evidence &a,const Status &cc,const Evidence &b,uint64_t now,bool aux=false) {
    return contact(a,cc,b,now,aux) && assigned(a.alt,a.pan,a.port,now,aux) &&
           assigned(b.alt,b.pan,b.port,now,aux) && int(b.alt.orientation)==cc.pin11;
}
inline bool quietData(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                      const nx_ucsi::View &p,uint64_t now) {
    return dataPartner(a,pan,p,now) && p.sampled-a.received>=nx_alt::Sample::freshnessMs;
}

template<class Evidence,class Status>
inline bool dataContact(const Evidence &a,const Status &cc,const Evidence &b,uint64_t now) {
    if (!contact(a,cc,b,now) || !quietData(a.alt,a.pan,a.port,now) ||
        !quietData(b.alt,b.pan,b.port,now)) return false;
    // The direction is supplied *only* by the PMIC and GPIO11. Do not
    // compare or reconstruct orientation from any past mux state.
    return cc.pin11==0 || cc.pin11==1;
}

// Retain identity, not permission. A second, independently sampled pair
// must be from the SAME event and PD contract and arrive before the
// original UCSI sample expires. The caller also matches both serials.
struct Link {
    uint64_t received=0, sampled=0;
    uint32_t event=0, notices=0, rdo=0, lastGen=0, lastStatus=0, capGen=0;
    unsigned bc=0, irq=0;
    uint64_t irqSince=0;
    unsigned mux=0,pin=0,orientation=0,hpd=0;
    template<class Evidence> static Link from(const Evidence &v) {
        const auto &p=v.port;
        return {v.alt.received,p.sampled,v.alt.events,v.pan.notices,p.contract.rdo,
                p.events.lastGen,p.events.lastStatus,p.events.capGen,p.contract.bc,
                unsigned(v.alt.irq)|(unsigned(v.alt.irqChain)<<1),v.alt.irqSince,
                v.alt.mux,v.alt.pin,v.alt.orientation,v.alt.hpd};
    }
    // Identity alone is not a time-limited grant. Only compare it
    // across operations that each perform their own two fresh GETs.
    bool sameAttachment(const Link &prior) const {
        return prior.received && prior.received==received &&
            event==prior.event && notices==prior.notices && rdo==prior.rdo &&
            lastGen==prior.lastGen && lastStatus==prior.lastStatus &&
            capGen==prior.capGen && bc==prior.bc && irq==prior.irq && irqSince==prior.irqSince &&
            mux==prior.mux && pin==prior.pin && orientation==prior.orientation && hpd==prior.hpd;
    }
    bool follows(const Link &prior,uint64_t now) const {
        return prior.sampled<sampled && now>=sampled && now-prior.sampled<nx_ucsi::View::validMs &&
               sameAttachment(prior);
    }
};

// Keep the last two independent, clean samples for one explicit PAN_EN
// experiment. The RX history merely restricts the experiment to an actual
// DP partner. It cannot supply a pin assignment, HPD level or routing.
struct Resubscribe {
    struct Pair {
        Link link{};
        unsigned gen=0, input=0, changes=0;
        uint64_t measured=0;
        bool next(const Pair &a,uint64_t now) const {
            return a.gen && a.gen+1==gen && a.input && a.input+1==input &&
                a.changes==changes && a.measured<link.sampled && link.follows(a.link,now);
        }
    } prior{}, latest{};
    template<class Input,class Battery>
    static Pair capture(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                        const nx_ucsi::View &p,const Input &i,const Battery &b,uint64_t now) {
        const auto &r=pan.rx;
        if (!port(a,pan,p,now) || pan.refreshBase || pan.notices==UINT32_MAX ||
            !p.generation || p.generation>INT32_MAX || p.events.indications==UINT32_MAX ||
            r.last!=nx_alt::PanRx::Port0 || r.at!=a.received || r.svid!=0xff01 ||
            !((r.mux==2 && ((r.dpam&63)==3 || (r.dpam&63)==5)) ||
              (r.mux==3 && ((r.dpam&63)==4 || (r.dpam&63)==6))) ||
            r.orientation<0 || r.orientation>1 || (r.dpam&192)==128 ||
            (a.problem==nx_alt::Sample::None && p.sampled-a.received<nx_alt::Sample::freshnessMs) ||
            (p.contract.rdo&0x80000000u) || !((p.contract.rdo>>28)&7u) || !(p.contract.rdo&(1u<<25)) ||
            !i.generation || i.generation==UINT32_MAX || !i.fresh(now) || i.error || i.voltageFault ||
            i.sampled<=p.sampled || i.uv<4750000 || i.uv>5250000 || i.ua<0 || i.ua==INT32_MAX ||
            !b.publishable() || b.phase!=6 || b.usb!=1 || !b.completedMs || b.completedMs>p.sampled ||
            p.sampled-b.completedMs>=5000 || b.deciC<50 || b.deciC>420 || b.percent<20) return {};
        struct Evidence {const nx_alt::Sample &alt; const nx_alt::Subscription::View &pan;
                         const nx_ucsi::View &port;};
        return {Link::from(Evidence{a,pan,p}),p.generation,i.generation,p.events.indications,i.sampled};
    }
    void record(const Pair &p) {
        if (!p.gen || (p.gen==latest.gen && p.input==latest.input)) return;
        prior=latest;
        latest=p;
    }
    bool accepts(const Pair &p,uint64_t now) const {
        return p.gen && p.gen==latest.gen && p.input==latest.input && p.measured==latest.measured &&
            p.link.sampled==latest.link.sampled && p.next(prior,now);
    }
};
} // namespace nx_display_usb
