// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure cross-check for WlanPower's backend. No MMIO, votes or GPIO changes.
#pragma once
#include "NxWcnPower.h"
#include "NxWcnSpmi.h"

namespace nx_wcn {
static_assert(gpio3 == 8 && resourceCount == 15, "NX729J SPMI and cmd-db layout");
enum class ClockRoute : uint8_t { Unknown, Mismatch, Matched };
struct WlanReadiness {
    // Same bit order as resources[]. Only S5G and S2G can be requested.
    // L15B, S4E, S4G, S6G, L1E and L3E must already be on and in regulation.
    static constexpr uint32_t dedicated = 0x05, shared = 0xfa;
    uint32_t unknown = 0xff;           // absent, failed, invalid or unsettled
    uint32_t sharedBlocked = shared;   // includes unknown shared supplies
    uint32_t wlanOff = 0;              // both bits clear, not permission to vote
    bool clockEnabled = false;         // GPIO3 enable bit only
    ClockRoute clockRoute = ClockRoute::Unknown;
    bool complete = false;             // all nine typed observations present

    // Diagnostic matches only. Neither the failed S4G page nor a GPIO
    // buffer setting can confirm a supply, ownership or a running clock.
    bool s4gBit3At1304 = false;
    bool gpioAuxKnown = false, dtestMatches = false, driveMatches = false;
    bool gpioAuxMatches() const { return gpioAuxKnown && dtestMatches && driveMatches; }

    unsigned offCount() const { return (wlanOff & 1) + ((wlanOff >> 2) & 1); }
};

// Wire observed STATUS 0x87/0x8f at raw selector 0x0518 (1304), with
// ENABLE 0x80. Do not assign electrical meaning to STATUS bit 3 or mask
// it out of stability checks. A matching recheck never replaces Changed.
inline bool wireS4gTransition(const Observation &o) {
    constexpr uint32_t bit3 = 0x08000000u;
    return (o.failed & 0x10) && !((o.valid | o.enabled | o.regulated) & 0x10) &&
           !o.selector[4] && ((o.errors >> 12) & 7) == Changed && o.kinds[4] == 0x1c11 &&
           (o.s4gFirst & ~bit3) == 0x87800518u && (o.s4gFirst ^ o.s4gSecond) == bit3 &&
           (o.s4gChecks == 1 || o.s4gChecks == 2) && !o.s4gError &&
           (o.s4gLast == o.s4gFirst || o.s4gLast == o.s4gSecond);
}

inline WlanReadiness spmiReadiness(int status, const Observation &o) {
    WlanReadiness r{};
    const uint32_t seen = o.valid | o.failed;
    if ((o.valid & o.failed) || (seen & ~0x1ffu) || (o.owned & ~seen) ||
        ((o.enabled | o.regulated) & ~(o.valid & 0xffu)) ||
        (o.errors >> (3 * pages)) || o.clock > 0xffffff || o.clockMux > 0xffff ||
        (!(o.valid & 0x100) && (o.clock || o.clockMux))) return r;
    if (status == 2) {
        if (o.valid != 0x1ff) return r;
    } else if (status == -4) {
        if (seen != 0x1ff || !o.failed) return r;
    } else if (status == -3) {
        // A timeout is terminal. Only a contiguous prefix can be observed.
        if ((seen & (seen + 1)) || !(o.failed & ((seen + 1) >> 1))) return r;
    } else return r;

    // Reports before the LDO page correction only carried aggregate masks.
    // They can describe past on/off bits but cannot corroborate a PowerSample.
    bool legacy = !o.errors && !o.owned;
    for (auto kind : o.kinds) if (kind) legacy = false;
    uint32_t usable = o.valid;
    for (unsigned i = 0; i < pages; ++i) {
        const uint32_t bit = 1u << i;
        if (i < gpio3 && (o.selector[i] > 0xffff || (!(o.valid & bit) && o.selector[i]))) return {};
        if (legacy) continue;
        const unsigned err = (o.errors >> (3 * i)) & 7;
        if (err > Changed || bool(err) != bool(o.failed & bit) ||
            (err == Timeout) != (status == -3 && bit == ((seen + 1) >> 1))) return {};
        if (!(o.valid & bit)) continue;
        const unsigned type = o.kinds[i] >> 8;
        const bool ldo = i == 1 || i == 6 || i == 7;
        if (i == gpio3 ? o.kinds[i] < 0x1010 || o.kinds[i] > 0x1013 :
            ldo ? type != 4 && type != 0x21 : type != 3 && type != 0x1c && type != 0x22)
            usable &= ~bit;
    }
    r.unknown = 0xffu & (~usable | (o.enabled ^ o.regulated));
    r.sharedBlocked = WlanReadiness::shared & (r.unknown | ~o.enabled);
    r.wlanOff = WlanReadiness::dedicated & ~(r.unknown | o.enabled);
    r.s4gBit3At1304 = wireS4gTransition(o);
    if (usable & (1u << gpio3)) {
        // Wire GPIO3: LV VIN2, DTEST disabled, CMOS low drive. A17
        // specifies the route and bias, leaving these two bytes inherited.
        if (o.kinds[gpio3] == 0x1012 && (o.gpioAux >> 16) == 1) {
            r.gpioAuxKnown = true;
            r.dtestMatches = !(o.gpioAux & 0xff00);
            r.driveMatches = (o.gpioAux & 0xff) == 1;
        }
        // A17 alt_sleep_clk_default, PMK8550 GPIO3. Linux v6.18.66
        // drivers/pinctrl/qcom/pinctrl-spmi-gpio.c, LV/MV register layout.
        // 46[7] enabled, 41[2:0] VIN0, 40[1:0] output only.
        // 44[7,3:0] non-inverted func1, 42[2:0] bias disabled.
        r.clockEnabled = (o.clock & (1u << 23)) != 0;
        if ((o.clock & 0x800703u) != 0x800001u || (o.clockMux & 0x8f07u) != 0x0205u)
            r.clockRoute = ClockRoute::Mismatch;
        else if (!legacy)
            r.clockRoute = ClockRoute::Matched; // configuration only, no proof of oscillation
    }
    r.complete = !legacy && status == 2 && usable == 0x1ff;
    return r;
}

// A veto inside Backend::read, with both samples taken under the same lease.
// The backend must independently verify board routing and decode each active
// selector for its precise PMIC type. No assumption that a raw value is mV.
// The caller still passes the original PowerSample to WlanPower for its
// voltage limits, saved AP votes, ownership, clock and sequencing checks.
template<class Decode>
bool corroboratesPower(int status, const Observation &o, const PowerSample &s, Decode decode) {
    const auto r = spmiReadiness(status, o);
    if (!r.complete || r.unknown || r.sharedBlocked || r.clockRoute != ClockRoute::Matched ||
        !s.nx729jA17_1107 || !s.exclusive || !s.sleepClockLive) return false;
    for (unsigned i = 0; i < 12; ++i) {
        const uint32_t bit = 1u << i;
        const Rail &rail = s.rail[i];
        if (r.wlanOff & bit) {
            // Only the owner of a saved AP request can attest RestorableOff.
            // The selector of an off regulator can contain a stale value.
            if (rail.state != Supply::RestorableOff) return false;
            continue;
        }
        if (rail.state != Supply::InheritedOn &&
            (!(WlanReadiness::dedicated & bit) || rail.state != Supply::OwnedOn)) return false;
        if (!rail.mv) return false;
        // L1G, L3G, L1D and L17B are independent guards outside this sweep.
        if (i >= gpio3) continue;
        uint16_t mv = 0;
        if (!decode(candidate[i], o.kinds[i], uint16_t(o.selector[i]), mv) || mv != rail.mv) return false;
    }
    return true;
}
} // namespace nx_wcn
