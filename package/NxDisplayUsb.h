// SPDX-License-Identifier: BSD-2-Clause-Patent
// Passive USB2 inspection on a powered, single-cable display. No evidence
// here grants a PHY, a display route, a data transfer or a power change.
#pragma once
#include "NxQmp.h"

namespace nx_display_usb {
// On fbbecf0 the first registered GET acknowledges the insertion and
// withdraws the earlier PAN (CCI 20000002). A *different*, clean GET can
// identify the data partner without learning HPD or the lane assignment.
// Do not replay the withdrawn event, even when it is only a few ms old.
constexpr uint32_t partner=0x406b0000u;
inline bool port(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan,
                 const nx_ucsi::View &p,uint64_t now) {
    using Pan=nx_alt::Subscription;
    const auto &e=p.events;
    return p.fresh(now) && p.sampled && p.status==partner && !p.error && p.version==0x110 &&
        p.trace.cci==0x20000000 && e.basic && e.enabled && e.connectors==1 &&
        e.indications && e.indications==e.confirmed && e.capGen && e.capGen<=e.lastGen &&
        e.lastGen<p.generation && (e.lastStatus&0xffff8000u)==partner &&
        p.contract.generation==p.generation && p.contract.rdo && p.contract.bc<=3 &&
        pan.state==Pan::Listening && !pan.error && !pan.waiting && pan.notices &&
        pan.notices==pan.confirmed && a.listening && a.events && a.received &&
        a.received<p.sampled && !a.irq && !a.irqChain && !a.irqSince &&
        (a.problem==nx_alt::Sample::Change || a.problem==nx_alt::Sample::None);
}

template<class Evidence, class Status>
inline bool contact(const Evidence &a,const Status &cc,const Evidence &b,uint64_t now) {
    const auto &x=a.port;
    const auto &y=b.port;
    if (a.pending || b.pending || !port(a.alt,a.pan,x,now) || !port(b.alt,b.pan,y,now) ||
        x.generation!=y.generation || x.sampled!=y.sampled ||
        x.contract.rdo!=y.contract.rdo || x.contract.bc!=y.contract.bc ||
        x.events.indications!=y.events.indications || x.events.lastGen!=y.events.lastGen ||
        x.events.lastStatus!=y.events.lastStatus || x.events.capGen!=y.events.capGen ||
        a.pan.notices!=b.pan.notices || a.alt.events!=b.alt.events ||
        a.alt.received!=b.alt.received || a.alt.problem!=b.alt.problem ||
        a.alt.hpd!=b.alt.hpd || a.alt.orientation!=b.alt.orientation ||
        a.alt.mux!=b.alt.mux || a.alt.pin!=b.alt.pin || a.alt.svid!=b.alt.svid ||
        !cc.directionMatches() || cc.raw.state!=2 || cc.failedApid>=0 ||
        cc.failedPpid || cc.failedStatus || cc.src || cc.raw.sink!=2 || cc.raw.sm!=0x19 ||
        cc.raw.misc!=(cc.pin11?0xabu:0xa9u)) return false;
    return cc.contact().matchesAttachment(y.generation,partner,cc.pin11==1);
}
} // namespace nx_display_usb
