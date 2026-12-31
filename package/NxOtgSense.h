// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J USBIN telemetry with a bus-powered hub. Report only: these
// observations never grant ownership, override VBUS_DETECT, energize
// VBUS or select a PHY route. No register or message operations here.
#pragma once
#include "NxQmp.h"
#include "NxUsbInput.h"
#include "NxBatteryState.h"

namespace nx_otg {
// Exact clean UCSI 1.x signature observed on 27867a2. UFP partner,
// USB capability, source, connected, Type-C mode 5. Not a PD contract.
static constexpr uint32_t sourceWord = 0x403d0000u;

// Only the never-assigned port seen with the bus-powered unit. A quiet
// HPD level after DP was active is insufficient, as is an expired PAN.
inline bool quiet(const nx_alt::Sample &a,const nx_alt::Subscription::View &pan) {
    using Pan=nx_alt::Subscription;
    return pan.state==Pan::Listening && !pan.waiting && !pan.error &&
        !pan.notices && !pan.confirmed && a.listening && !a.events && !a.received &&
        !a.irqChain && !a.irqSince && a.problem==nx_alt::Sample::None &&
        a.orientation==2 && !a.mux && !a.svid && !a.pin && !a.hpd && !a.irq;
}

inline bool settled(const nx_ucsi::View &p,uint64_t now) {
    const auto &e=p.events;
    return p.fresh(now) && p.generation && p.sampled && !p.error &&
        (p.version==0x110 || p.version==0x120) && p.status==sourceWord &&
        e.basic && e.enabled && e.connectors==1 && e.indications &&
        e.indications==e.confirmed && e.lastGen && e.lastGen<=p.generation &&
        (e.lastStatus & 0xffff8000u)==sourceWord &&
        p.contract.generation==p.generation && !p.contract.rdo;
}

enum class Observation : uint8_t {
    NoPort, Changed, Battery, NoInput, Unpaired, Zero, Outside, Current, Near5V
};
inline const char *name(Observation r) {
    switch (r) {
        case Observation::NoPort: return "no-port";
        case Observation::Changed: return "changed";
        case Observation::Battery: return "battery";
        case Observation::NoInput: return "no-input";
        case Observation::Unpaired: return "unpaired";
        case Observation::Zero: return "usbin-zero";
        case Observation::Outside: return "usbin-outside";
        case Observation::Current: return "usbin-current";
        case Observation::Near5V: return "usbin-near5";
    }
    return "unknown";
}

// Copy all three reports under the battery lock. Pending work, PAN
// activity and cable changes must be checked by the caller. USBIN
// CURRENT_NOW=0 is a reading, not a measurement of downstream load.
inline Observation inspect(const nx_ucsi::View &p,
                           const nx_battery::UsbInput::View &i,
                           const nx_battery::Reading &b, uint64_t now) {
    if (!p.fresh(now) || !p.sampled || !p.generation || p.error ||
        (p.version!=0x110 && p.version!=0x120)) return Observation::NoPort;
    if (!settled(p,now)) return Observation::Changed;
    if (b.phase!=6 || !b.publishable() || b.usb!=0 || b.status!=2 || b.ua>0 ||
        !b.sampledMs || b.completedMs<b.sampledMs || b.completedMs>now ||
        now-b.sampledMs>=nx_battery::Reading::maxAgeMs) return Observation::Battery;
    if (!i.fresh(now) || i.error || !i.generation || i.uv<0 || i.uv==INT32_MAX ||
        i.ua==INT32_MIN || i.ua==INT32_MAX) return Observation::NoInput;
    // A new battery round or a new GET cannot reuse the previous pair.
    if (b.completedMs>p.sampled || p.sampled-b.completedMs>=5000 ||
        i.sampled<=p.sampled) return Observation::Unpaired;
    if (!i.uv) return Observation::Zero;
    if (i.uv<4500000 || i.uv>5500000) return Observation::Outside;
    if (i.ua) return Observation::Current;
    return Observation::Near5V;
}

enum class Contact : uint8_t { Invalid, Fault, Other, NoDetect, Detect };
inline const char *name(Contact c) {
    switch (c) {
        case Contact::Invalid: return "invalid";
        case Contact::Fault: return "fault";
        case Contact::Other: return "other";
        case Contact::NoDetect: return "rd-no-detect";
        case Contact::Detect: return "rd-detect";
    }
    return "unknown";
}

// Supply Status::contact() from a fresh, independently direction-checked
// CC observation of this GET. MISC bit 7 was high on an open port too.
// A clear bit 5 in source mode is not proof of 0 V. Keep it distinct
// from the normal, detected VBUS path in Contact::matchesAttachment().
inline Contact contact(const nx_qmp::Contact &cc, const nx_ucsi::View &p) {
    if (!cc.valid || p.phase!=nx_ucsi::View::Ready || p.error || !p.generation ||
        cc.generation!=p.generation || cc.status!=p.status) return Contact::Invalid;
    if (cc.misc & 0x14u) return Contact::Fault; // VBUS_ERROR or VCONN_OC
    if (cc.status!=sourceWord || (cc.misc & 0x49u)!=0x49u || cc.sink ||
        (cc.src & ~0x20u)!=8u) return Contact::Other;
    if (cc.misc & 0x20u)
        return cc.sm && !(cc.sm & 0xc0u) ? Contact::Detect : Contact::Other;
    return cc.sm==0xb9 ? Contact::NoDetect : Contact::Other;
}
} // namespace nx_otg
