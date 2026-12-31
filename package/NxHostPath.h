// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J USB data path evidence. This is a pure diagnostic. It cannot
// acquire a PHY, enable VBUS, switch roles or authorize a controller.
#pragma once
#include "NxTypeC.h"

namespace nx_host_path {
using Pan = nx_alt::Subscription;

// The caller copies each tuple atomically, bracketing one connectedSample.
// Use the ADSP worker's millisecond time base. Do not cache a CC sample.
struct Evidence {
    nx_alt::Sample alt{};
    Pan::View pan{};
    nx_ucsi::View port{};
    bool pending = false;
};

// Protocol candidates only. A USB mux does not prove that a cable has
// SuperSpeed pairs, that the link trained, or that any devices enumerated.
struct Result {
    const char *path;
    const char *reason;
    bool usb2, usb3;
};

inline Result blocked(const char *reason) { return {"blocked", reason, false, false}; }

// A plain USB partner may generate no Alt Mode notifications. Require
// the untouched sample on a live channel, never an expired or withdrawn
// event, even if a counter has been reset.
inline bool noAltEvent(const nx_alt::Sample &a) {
    return a.listening && !a.events && !a.received && !a.irqChain && !a.irqSince &&
           a.problem == nx_alt::Sample::None &&
           a.orientation == 2 && !a.mux && !a.svid && !a.pin && !a.hpd && !a.irq;
}

inline Result assess(const Evidence &before, const nx_port_live::Status &cc,
                     const Evidence &after, uint64_t now) {
    if (before.pending || after.pending) return blocked("pending");
    const auto &p = after.port;
    const auto &old = before.port;
    if (!old.fresh(now) || !p.fresh(now) || !p.generation || old.error || p.error ||
        (p.version != 0x110 && p.version != 0x120)) return blocked("ucsi");
    if (old.generation != p.generation || old.status != p.status ||
        old.version != p.version || old.sampled != p.sampled ||
        !nx_ucsi::View::stableForRouting(p.status)) return blocked("changed");

    // UCSI reports the partner, not the local data role. A PD dock may
    // source power and still be the data UFP. Rp alone says nothing about it.
    if (!(p.status & (1u << 21))) return blocked("no-usb");
    const unsigned peer = p.status >> 29, mode = (p.status >> 16) & 7;
    const bool source = p.status & (1u << 20);
    if (peer != 1 && peer != 2 && peer != 4) return blocked("partner");
    const bool swapped = peer == 1 ? source : !source;
    if (!mode || mode > 5 || (swapped && mode != 3)) return blocked("power");

    const auto &pan = after.pan;
    if (before.pan.state != Pan::Listening || pan.state != Pan::Listening ||
        before.pan.error != Pan::None || pan.error != Pan::None) return blocked("pan");
    if (before.pan.waiting || pan.waiting || pan.notices != pan.confirmed ||
        before.pan.notices != before.pan.confirmed) return blocked("pan-ack");
    const auto &a = after.alt;
    const auto &b = before.alt;
    if (before.pan.notices != pan.notices) return blocked("changed");
    if (!pan.notices && (!noAltEvent(a) || !noAltEvent(b))) return blocked("pan-ack");

    if (cc.state != 2 || cc.raw.state != 2 || cc.attach != nx_port_live::Status::Attached ||
        cc.failedApid >= 0 || cc.failedPpid || cc.failedStatus) return blocked("pmic");
    if (!cc.ucsiValid || cc.generation != p.generation || cc.ucsi != p.status)
        return blocked("changed");
    if (!cc.directionMatches()) return blocked("direction");

    if (!pan.notices) {
        // UCSI identifies the USB partner independently of a lane mux.
        // All change flags must be clear, including cumulative flags on
        // this firmware. Do not synthesize a PAN event or a QMP Route.
        if (p.status & 0xffffu) return blocked("changed");
        const auto same = [](const char *value, const char *expected) {
            if (!value) return false;
            while (*expected && *value == *expected) { ++value; ++expected; }
            return *value == *expected;
        };
        if ((p.status & (1u << 22)) || !same(cc.dp, "inactive")) return blocked("mux");
        if (!same(cc.vbus, "present") || !same(cc.cc, cc.pin11 ? "cc2" : "cc1") ||
            !same(cc.power, source ? "source" : "sink") || !same(cc.data, peer == 1 ? "device" : "host") ||
            !cc.contact().matchesAttachment(p.generation, p.status, cc.pin11 == 1))
            return blocked("cc");
        return {peer == 1 ? "device" : source ? "source-host" : "pd-host", "usb2-only", true, false};
    }

    if (!a.fresh(now) || !b.fresh(now)) return blocked("alt");
    // Some port notifications can precede subscription. Compare the PAN
    // counters and event serials separately, never assume equal origins.
    if (a.events != b.events || a.received != b.received ||
        a.irqChain != b.irqChain || a.irqSince != b.irqSince ||
        a.orientation != b.orientation || a.mux != b.mux || a.svid != b.svid ||
        a.pin != b.pin || a.hpd != b.hpd || a.irq != b.irq) return blocked("changed");
    if (!a.confirmedBy(p.sampled,now)) return blocked("order");
    const auto route = nx_qmp::Route::select(a, pan, p, false, now);
    if (!route.consistent() || route.data == nx_qmp::Data::None) return blocked("mux");
    if (cc.pin11 != int(route.reverse)) return blocked("direction");
    if (!cc.contact().matches(route)) return blocked("cc");

    // DP assignments C/E occupy the high-speed lanes, leaving USB2 D+/D-.
    // A source-host result describes an observed source, never a request.
    const char *path = route.data == nx_qmp::Data::Device ? "device" :
                       route.source ? "source-host" : "pd-host";
    return {path, "ok", true, route.usb3()};
}
} // namespace nx_host_path
