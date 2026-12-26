// SPDX-License-Identifier: BSD-2-Clause-Patent
// SPMI observer for the NX729J A17 radio. Never map the SPMI write channels.
#pragma once
#include "BootResetCore.h"

namespace nx_wcn {
// A17: pmk8550@0, pm8550@1, pm8550vs@4 (E), pm8550vs@6 (G).
// These are candidate pages, NOT an assignment of power ownership. The
// first six follow the CNSS rail order. Include the two PCIe PHY rails.
// L15B, L1E and L3E PPIDs follow live SM8550 S23 observations. Only
// borrow the page numbers, never its radio wiring or regulator requests.
// https://github.com/MahanYTT/s23-windows-11/blob/11249a83ab560a87d3260068455cb22ccbd30584/docs/archive/PCIE0_PROBE_AUDIT.md#L48-L60
constexpr uint16_t candidate[] = {0x6a7, 0x1cf, 0x69e, 0x4a4, 0x6a4, 0x6aa, 0x4c1, 0x4c3, 0x0ba};
constexpr unsigned pages = sizeof candidate / sizeof *candidate;
constexpr unsigned gpio3 = pages - 1;
enum : unsigned { Missing = 1, Ambiguous, Timeout, Denied, WrongType, Changed };
static_assert(3 * pages <= 32 && Changed < 8, "SPMI error packing");
struct Reading {
    uint16_t kind;     // TYPE:SUBTYPE
    uint8_t status, enable, low, high, pull, source, dtest, drive;
    uint32_t raw() const {
        return uint32_t(status) << 24 | uint32_t(enable) << 16 | uint32_t(high) << 8 | low;
    }
};
struct Observation {
    uint32_t valid, failed, enabled, regulated;
    uint32_t selector[8], clock, clockMux;
    uint32_t errors;  // Three bits per candidate, zero on success or if not sampled.
    uint32_t owned;   // Selected APID belongs to EE0. Does not imply a power vote.
    uint16_t kinds[pages];  // Last complete TYPE:SUBTYPE, including rejected types.
    // Optional S4G diagnostics. Only the first disagreeing pair is retained.
    // Checks counts additional pairs attempted. Last requires checks && !error.
    uint32_t s4gFirst, s4gSecond, s4gChecks, s4gError, s4gLast;
    uint32_t gpioAux;  // bit 16 valid, bits 15:8 DTEST, bits 7:0 drive
};

// Select the sole matching APID, or the unique one owned by this EE.
// IRQ ownership is not required for an observer read.
inline int observerId(const br_arbiter &arb, unsigned count, unsigned page, bool &selectedOwner) {
    int first = -1, owned = -1;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t word = arb.core[BR_APID_MAP / 4 + i];
        if (((word >> 8) & 0xfff) != page) continue;
        first = first == -1 ? int(i) : -2;
        if ((arb.cnfg[BR_CNFG_OWNER / 4 + i] & 7) == arb.ee)
            owned = owned == -1 ? int(i) : -2;
    }
    selectedOwner = owned >= 0;
    return owned == -1 ? first : owned;
}

template<class Read>
unsigned samplePage(unsigned index, int apid, Read read, Reading &out, Observation *detail = nullptr) {
    out = {};
    if (index >= pages || apid >= 768) return Missing;
    if (apid < 0) return apid == -1 ? Missing : Ambiguous;
    // Linux v6.18.66 qcom_spmi-regulator.c and pinctrl-spmi-gpio.c.
    // Unknown peripherals expose only type/subtype, never control bytes.
    const bool trace = detail && candidate[index] == 0x6a4;
    Reading last{};
    for (unsigned pass = 0; pass < (trace ? 6u : 2u); ++pass) {
        const bool recheck = pass >= 2;
        if (recheck) detail->s4gChecks = pass / 2;
        auto reject = [&](unsigned reason) {
            if (recheck) detail->s4gError = reason;
            return reason;
        };
        Reading r{};
        uint8_t type = 0, sub = 0;
        unsigned err = 0;
        auto reg = [&](uint8_t offset, uint8_t &dst) {
            if (err) return;
            const int rc = read(apid, offset, &dst);
            if (rc) err = rc == 1 ? Timeout : Denied;
        };
        reg(4, type);
        reg(5, sub);
        if (err) return reject(err);
        r.kind = uint16_t(type) << 8 | sub;
        out.kind = r.kind;
        const bool isGpio = index == gpio3;
        const bool ldo = index == 1 || index == 6 || index == 7;
        if (isGpio ? (type != 0x10 || sub < 0x10 || sub > 0x13)
                   : ldo ? (type != 4 && type != 0x21)
                         : (type != 3 && type != 0x1c && type != 0x22)) return reject(WrongType);
        // Even a supported peripheral change ends detailed sampling immediately.
        if (detail && pass && r.kind != last.kind) return reject(Changed);
        if (!isGpio) reg(8, r.status);
        reg(0x46, r.enable);
        reg(0x40, r.low);
        reg(0x41, r.high);
        if (isGpio) {
            reg(0x42, r.pull);
            if (detail) reg(0x43, r.dtest);
            reg(0x44, r.source);
            if (detail) reg(0x45, r.drive);
        }
        if (err) return reject(err);
        if (!(pass & 1)) {
            last = r;
            continue;
        }
        if (r.kind == last.kind && r.raw() == last.raw() &&
            r.pull == last.pull && r.source == last.source &&
            r.dtest == last.dtest && r.drive == last.drive) {
            if (recheck) {
                // Later agreement is diagnostic only. Never publish this rail
                // as valid after an unstable first pair.
                detail->s4gLast = r.raw();
                return Changed;
            }
            out = r;
            return 0;
        }
        if (!trace) return Changed;
        if (!recheck) {
            detail->s4gFirst = last.raw();
            detail->s4gSecond = r.raw();
        }
    }
    if (trace) detail->s4gError = Changed;
    return Changed;
}

template<class Read, class Log>
int observe(const br_arbiter &arb, Read read, Log log, Observation &result, bool detailed = false) {
    result = {};
    // Match the arbiter layout actually observed on this installation.
    if (arb.ee || !arb.core || !arb.cnfg || arb.core[0] != 0x70000001u ||
        (arb.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK) != 768) return -2;
    for (unsigned i = 0; i < pages; ++i) {
        bool selectedOwner;
        const int apid = observerId(arb, 768, candidate[i], selectedOwner);
        Reading r{};
        const unsigned err = samplePage(i, apid, read, r, detailed ? &result : nullptr);
        if (selectedOwner) result.owned |= 1u << i;
        result.errors |= err << (3 * i);
        result.kinds[i] = r.kind;
        log(candidate[i], apid, err, r);
        if (err) {
            result.failed |= 1u << i;
            if (err == Timeout) return -3;  // never reuse a timed-out channel
            continue;
        }
        result.valid |= 1u << i;
        if (i == gpio3) {
            result.clock = r.raw();
            result.clockMux = uint32_t(r.source) << 8 | r.pull;
            if (detailed) result.gpioAux = 0x10000u | uint32_t(r.dtest) << 8 | r.drive;
        } else {
            result.selector[i] = r.raw() & 0xffffu;
            if (r.enable & 0x80) result.enabled |= 1u << i;
            if (r.status & 0x80) result.regulated |= 1u << i;
        }
    }
    return result.failed ? -4 : 2;
}
} // namespace nx_wcn
