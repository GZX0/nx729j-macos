// SPDX-License-Identifier: BSD-2-Clause-Patent
// Report the wiring advertised by a powered USB-C display. No controller
// grant, lane selection, voltage inference, or proof of an enumerated hub.
#pragma once
#include "NxHostPath.h"

namespace nx_dp_usb {
enum class Signal : uint8_t {
    Pending, PortUnavailable, PortExpired, PortUnconfirmed, PortChanged,
    PanUnconfirmed, PanExpired, PanInvalid, Assignment, Changed, Order, Contact,
    HpdTransition, IrqActivity, HpdLow, HpdHigh
};
enum class Pin : uint8_t { Unknown, C=3, D=4 };
enum class Usb2 : uint8_t { Unknown, NotAdvertised, IndependentPair };
enum class SuperSpeed : uint8_t { Unknown, OccupiedByDp, SharedWithDp };

inline bool relevant(const nx_alt::Sample &a) {
    return a.events && a.svid==0xff01 &&
           ((a.mux==2 && a.pin==3) || (a.mux==3 && a.pin==4));
}

// A connector change withdraws the assignment but leaves the event time.
// The last port-0 header can explain what was lost. It must never restore
// HPD, orientation or a lane plan, even after a successful subsequent GET.
inline bool withdrawn(const nx_host_path::Evidence &e,const nx_port_live::Status &cc) {
    const auto &a=e.alt;
    const auto &rx=e.pan.rx;
    if (!cc.ucsiValid || cc.ucsi!=0x406b0000u || e.port.status!=cc.ucsi ||
        !cc.generation || cc.generation!=e.port.generation || !a.events ||
        a.problem==nx_alt::Sample::None || a.svid || a.mux || a.pin ||
        rx.last!=nx_alt::PanRx::Port0 || !rx.accepted || rx.port || rx.op!=0x16 ||
        rx.type!=2 || rx.length!=32 || rx.at!=a.received || rx.svid!=0xff01 ||
        rx.dpam<0 || rx.dpam>255) return false;
    const unsigned pin=unsigned(rx.dpam)&63u;
    return (rx.mux==2 && pin==3) || (rx.mux==3 && pin==4);
}

inline const char *signalName(Signal signal) {
    switch (signal) {
        case Signal::Pending: return "pending";
        case Signal::PortUnavailable: return "ucsi";
        case Signal::PortExpired: return "ucsi-expired";
        case Signal::PortUnconfirmed: return "ucsi-ack";
        case Signal::PortChanged: return "ucsi-changed";
        case Signal::PanUnconfirmed: return "pan-ack";
        case Signal::PanExpired: return "pan-expired";
        case Signal::PanInvalid: return "pan-invalid";
        case Signal::Assignment: return "assignment";
        case Signal::Changed: return "changed";
        case Signal::Order: return "order";
        case Signal::Contact: return "contact";
        case Signal::HpdTransition: return "edge";
        case Signal::IrqActivity: return "irq";
        case Signal::HpdLow: return "low";
        case Signal::HpdHigh: return "high";
    }
    return "unknown";
}

struct Report {
    Signal signal;
    Pin pin=Pin::Unknown;
    Usb2 usb2=Usb2::Unknown;
    uint32_t generation=0, event=0;
    // Pin D leaves a SuperSpeed TX/RX pair in the protocol plan. Neither
    // the cable's actual wiring nor a trained PHY is observable here.
    SuperSpeed superSpeed() const {
        return pin==Pin::C ? SuperSpeed::OccupiedByDp :
               pin==Pin::D ? SuperSpeed::SharedWithDp : SuperSpeed::Unknown;
    }
    template<class Print>
    int format(char *buf, unsigned room, Print print) const {
        const auto ss=superSpeed();
        return print(buf,room," dp_sig=%s dp_pin=%s dp_dpair=%s dp_ss=%s",signalName(signal),
                     pin==Pin::C ? "c" : pin==Pin::D ? "d" : "unknown",
                     usb2==Usb2::IndependentPair ? "independent" :
                     usb2==Usb2::NotAdvertised ? "unadvertised" : "unknown",
                     ss==SuperSpeed::OccupiedByDp ? "occupied" :
                     ss==SuperSpeed::SharedWithDp ? "shared" : "unknown");
    }
};

// Both values must be copies made under the battery lock bracketing the
// same live CC observation, using the worker's monotonic millisecond clock.
// Compare PAN and Alt serials independently: pre-subscription events exist.
inline Report inspect(const nx_host_path::Evidence &before, const nx_port_live::Status &cc,
                      const nx_host_path::Evidence &after, uint64_t now) {
    using Port=nx_ucsi::View;
    using Pan=nx_alt::Subscription;
    using Alt=nx_alt::Sample;
    const auto &old=before.port;
    const auto &p=after.port;
    const auto &b=before.alt;
    const auto &a=after.alt;
    for (unsigned index=0;index<2;++index) {
        const auto &v=index ? after : before;
        const auto &pan=v.pan;
        if (pan.state!=Pan::Listening || pan.error!=Pan::None || pan.waiting ||
            !pan.notices || pan.notices!=pan.confirmed) return {Signal::PanUnconfirmed};
        const auto &alt=v.alt;
        if (!alt.listening || !alt.events) return {Signal::PanInvalid};
        if (!alt.recent(now)) return {Signal::PanExpired};
        if (alt.problem!=Alt::None || alt.hpd>1 || alt.irq>1 || (!alt.hpd && (alt.irq || alt.irqChain)) ||
            (!alt.irqChain && alt.irqSince) || (alt.irqChain && alt.irqSince>=alt.received))
            return {Signal::PanInvalid};
        if (alt.irqChain && now-alt.irqSince>=Alt::freshnessMs)
            return {Signal::PanExpired};
    }
    if (!old.generation || old.generation!=p.generation) return {Signal::PortChanged};
    if (a.pin!=b.pin || a.mux!=b.mux || a.svid!=b.svid || a.orientation!=b.orientation)
        return {Signal::Changed};
    if (!relevant(a) || a.orientation>1) return {Signal::Assignment};
    const bool pinC=a.pin==3;
    // The PMIC worker expires the previous GET on a real HPD edge. Keep
    // the edge visible, but never associate either lane plan with it.
    if (a.hpd!=b.hpd) return {Signal::HpdTransition};
    // nx_port_evidence also returns false when a cached GET has expired.
    // Preserve that reason without trusting any pending lane information.
    if (before.pending || after.pending) {
        const auto expired=[now](const Port &v) {
            return v.phase==Port::Expired || (v.phase==Port::Ready && !v.fresh(now));
        };
        return {expired(old) || expired(p) ? Signal::PortExpired : Signal::Pending};
    }
    for (unsigned index=0;index<2;++index) {
        const auto &port=index ? p : old;
        if (port.phase==Port::Expired) return {Signal::PortExpired};
        if (port.phase!=Port::Ready || port.error ||
            (port.version!=0x110 && port.version!=0x120)) return {Signal::PortUnavailable};
        if (!port.fresh(now)) return {Signal::PortExpired};
        const auto &e=port.events;
        if (!e.basic || !e.enabled || e.connectors!=1 || e.indications!=e.confirmed ||
            !e.capGen || e.capGen>port.generation || port.contract.generation!=port.generation ||
            (e.indications ? !e.lastGen || e.lastGen>port.generation : e.lastGen || e.lastStatus))
            return {Signal::PortUnconfirmed};
    }
    if (old.sampled!=p.sampled || old.status!=p.status ||
        old.version!=p.version || old.events.capGen!=p.events.capGen ||
        old.events.indications!=p.events.indications || old.events.lastGen!=p.events.lastGen ||
        old.events.lastStatus!=p.events.lastStatus || old.contract.rdo!=p.contract.rdo ||
        old.contract.bc!=p.contract.bc || (p.status&0xffffu) || !Port::stableForRouting(p.status))
        return {Signal::PortChanged};
    // A service IRQ can preserve a DP route across GETs. Deliberately
    // report that observation separately, including its falling edge.
    if (a.irq || b.irq || a.irqChain || b.irqChain) return {Signal::IrqActivity};
    if (a.events!=b.events || a.received!=b.received || before.pan.notices!=after.pan.notices)
        return {Signal::Changed};
    if (a.received>=p.sampled) return {Signal::Order};
    const auto route=nx_qmp::Route::select(a,after.pan,p,false,now);
    if (!route.consistent() || route.source ||
        route.mode!=(pinC ? nx_qmp::Mode::Dp4 : nx_qmp::Mode::Usb3Dp2))
        return {Signal::Assignment};
    if (cc.raw.state!=2 || cc.failedApid>=0 || cc.failedPpid || cc.failedStatus ||
        !cc.contact().matches(route)) return {Signal::Contact};
    // HPD describes the display sink. The USB capability comes from the
    // UCSI partner flags and the independent D+/D- pair exists in C and D.
    return {a.hpd ? Signal::HpdHigh : Signal::HpdLow, pinC ? Pin::C : Pin::D,
            route.data==nx_qmp::Data::Host ? Usb2::IndependentPair : Usb2::NotAdvertised,
            p.generation,a.events};
}
} // namespace nx_dp_usb
