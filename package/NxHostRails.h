// SPDX-License-Identifier: BSD-2-Clause-Patent
// Live NX729J eUSB2 warm-handoff check. Never votes on shared supplies.
#pragma once
#include "NxUsbSense.h"

namespace nx_usb { namespace hostrails {
// KFCheems fcd37871 sm8550-nubia-nx729j.dts:425,936-939,1163-1166.
// A17 DTBO14 fragment 13 ties ldob5/15 to PPID 1c5/1cf. The USB2
// PHY uses L1E/L3E. L3F belongs to the separate SuperSpeed path.
enum : unsigned { S6G, L15B, L1E, L3E, L5B, Count };
constexpr unsigned pages[Count] = {0x6aa, 0x1cf, 0x4c1, 0x4c3, 0x1c5};
static_assert(pages[S6G] == nx_wcn::candidate[5] && pages[L15B] == nx_wcn::candidate[1] &&
              pages[L1E] == nx_wcn::candidate[6] && pages[L3E] == nx_wcn::candidate[7]);

struct Report {
    enum : int {
        Stable = 2, Layout = -1, Channel = -2, TimedOut = -3, ReadError = -4,
        Type = -5, NotReady = -6, Unstable = -7, Range = -8, Mismatch = -9
    };
    int state;
    unsigned page; // PPID of the first failure, zero on success or bad layout.
    struct Rail {
        unsigned kind, status, enable, requested, applied;
        // STATUS samples packed earliest first. Selectors are in mV,
        // published after both passes agree. No ADC measurement or lease.
    } rail[Count];
    bool ready() const { return state == Stable && !page; }
};

constexpr bool kindMatches(unsigned i, unsigned kind) {
    if (i == S6G) return kind == 0x1c11;
    if (i == L15B) return kind == 0x04ae;
    if (i == L1E || i == L3E) return kind == 0x04ad;
    // PM8550 ldo5 is PLDO MV. BOOT.MXF.2.5.1 c60ac2f1 PmicLib
    // hw_module_type.h: unified non-vibrator 500/510/512/515 only.
    const unsigned sub = kind & 0xff;
    return i == L5B && (kind >> 8) == 4 &&
           ((sub >= 99 && sub <= 102) || (sub >= 122 && sub <= 125) ||
            (sub >= 144 && sub <= 147) || sub == 179);
}

constexpr bool inRange(unsigned i, unsigned mv) {
    // A17 allows 880..912 mV on L1E (896 observed with WLAN).
    // Linux 6.18 qcom-rpmh-regulator.c: NLDO515, PLDO and FTS525
    // at these voltages all use 8 mV steps.
    if (mv & 7) return false;
    switch (i) {
        case S6G: return mv >= 1800 && mv <= 2000;
        case L15B: return mv == 1800;
        case L1E: return mv >= 880 && mv <= 912;
        case L3E: return mv == 1200;
        case L5B: return mv == 3104;
        default: return false;
    }
}

// The caller holds ObserverGuard and live mappings throughout. A timeout
// retires the observer in the caller. No retries and no input from caches.
// Success only covers this sample. Recheck at each new handoff.
template<class Read>
[[nodiscard]] Report inspect(const br_arbiter &arb, Read read) {
    Report out{};
    out.state = Report::Layout;
    if (!sense_detail::layout(arb)) return out;
    sense_detail::Channel route[Count]{};
    out.state = Report::Channel;
    for (unsigned i = 0; i < Count; ++i) {
        out.page = pages[i];
        if (!route[i].find(arb, pages[i]) || route[i].owner == UINT32_MAX) return out;
    }
    out.state = Report::Unstable;
    const auto stable = [&] {
        if (!sense_detail::layout(arb)) return false;
        for (unsigned i = 0; i < Count; ++i) {
            if (route[i].valid(arb)) continue;
            out.page = pages[i];
            return false;
        }
        return true;
    };
    // Read in reverse on the return leg so both L15B passes lie between
    // the first and last observations of its parent S6G.
    uint32_t pairs[Count]{};
    for (unsigned pass = 0; pass < 2 * Count; ++pass) {
        const bool second = pass >= Count;
        const unsigned i = second ? 2 * Count - 1 - pass : pass;
        out.page = pages[i];
        auto &rail = out.rail[i];
        const auto byte = [&](uint8_t offset, uint8_t &v) {
            if (!stable()) return false;
            const int rc = read(route[i].apid, offset, &v);
            if (rc) {
                out.state = rc == 1 ? Report::TimedOut : Report::ReadError;
                return false;
            }
            return stable();
        };
        const auto identity = [&] {
            uint8_t type, sub;
            if (!byte(4, type) || !byte(5, sub)) return false;
            const unsigned kind = (unsigned(type) << 8) | sub;
            if (rail.kind && rail.kind != kind) return false;
            rail.kind = kind;
            if (kindMatches(i, kind)) return true;
            out.state = Report::Type;
            return false;
        };
        // PmicLib pm_pwr_alg.c:568,720,934. Require VREG_READY,
        // no OCP latch or unknown high flag, and software enable.
        const auto enabled = [&](unsigned slot) {
            uint8_t status, enable;
            if (!byte(8, status)) return false;
            rail.status |= unsigned(status) << (slot * 8);
            if ((status & 0xe0) != 0x80) { out.state = Report::NotReady; return false; }
            // FTS525 STATUS oscillates 87/8f in normal operation.
            // Preserve the raw samples, allow only this low-bit variation
            // on the buck and still require matching valid selectors.
            const unsigned delta = (rail.status & 0xff) ^ status;
            if (delta && !(i == S6G && delta == 8 && (status & ~8u) == 0x87)) return false;
            if (!byte(0x46, enable)) return false;
            rail.enable = enable;
            if (enable != 0x80) out.state = Report::NotReady;
            return enable == 0x80;
        };
        if (!identity() || !enabled(second ? 2 : 0)) return out;
        uint32_t pair = 0;
        for (unsigned j = 0; j < 4; ++j) {
            uint8_t value;
            if (!byte(0x40 + j, value)) return out;
            pair |= uint32_t(value) << (8 * j);
        }
        if (!enabled(second ? 3 : 1) || !identity() || (second && pair != pairs[i])) return out;
        pairs[i] = pair;
    }
    for (unsigned i = 0; i < Count; ++i) {
        out.page = pages[i];
        bool local;
        if (nx_wcn::observerId(arb, sense_detail::count, pages[i], local) != route[i].apid ||
            !stable()) return out;
    }
    for (unsigned i = 0; i < Count; ++i) {
        out.page = pages[i];
        auto &rail = out.rail[i];
        rail.requested = pairs[i] & 0xffff;
        rail.applied = pairs[i] >> 16;
        if (rail.requested != rail.applied) { out.state = Report::Mismatch; return out; }
        if (!inRange(i, rail.applied)) { out.state = Report::Range; return out; }
    }
    out.page = 0;
    out.state = Report::Stable;
    return out;
}
}} // namespace nx_usb::hostrails
