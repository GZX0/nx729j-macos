// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 S4G, shared with UFS VCCQ. Diagnostic only. This cannot
// repair a failed Observation, grant a power vote or measure voltage.
#pragma once
#include "NxWcnSpmi.h"

namespace nx_wcn {
struct S4g {
    enum : int32_t {
        Stable = 2, Layout = -1, Channel = -2, TimedOut = -3, ReadError = -4,
        Type = -5, NotReady = -6, Unstable = -7, Range = -8, Mismatch = -9, Bit3 = -10
    };
    int32_t state;
    uint32_t kind, requested, applied, status, enable;
    // status holds up to four STATUS samples, earliest in the low byte.
    // enable is the last EN_CTL byte. Retain both for fault diagnosis.
    // Only Stable, Mismatch and Bit3 publish repeatable selectors in mV.
    // Only Stable indicates full agreement within this independent sample.
};

// BOOT.MXF.2.5.1 c60ac2f1 QcomPkg/Library/PmicLib:
// pmic_devices/common/src/hw_module_type.h:63,484 (FTS525_CTL),
// drivers/smps/src/pm_smps_driver.c:58-74,224-230,263-266 (unified, 1 mV),
// drivers/pwr/src/pm_pwr_alg.c:568-597,720-745,934-937 (ready, VSET_VALID, OCP).
// The caller holds the observer lock and mappings throughout. read has
// br_read8 semantics and the caller retires the observer on a timeout.
template<class Read>
[[nodiscard]] S4g readS4g(const br_arbiter &a, Read read) {
    constexpr unsigned count = 768, page = 0x6a4;
    static_assert(candidate[4] == page);
    S4g s{};
    const auto layout = [&] {
        return !a.ee && a.core && a.cnfg && a.core[0] == 0x70000001 &&
               (a.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK) == count;
    };
    s.state = S4g::Layout;
    if (!layout()) return s;
    s.state = S4g::Channel;
    bool ours;
    const int apid = observerId(a, count, page, ours);
    if (apid < 0) return s;
    const uint32_t map = a.core[BR_APID_MAP / 4 + apid];
    const uint32_t owner = a.cnfg[BR_CNFG_OWNER / 4 + apid];
    if (((map >> 8) & 0xfff) != page || owner == UINT32_MAX || ((owner & 7) == 0) != ours)
        return s;
    const auto same = [&] {
        return layout() && a.core[BR_APID_MAP / 4 + apid] == map &&
               a.cnfg[BR_CNFG_OWNER / 4 + apid] == owner;
    };
    s.state = S4g::Unstable;
    auto byte = [&](uint8_t offset, uint8_t &value) {
        if (!same()) return false;
        const int error = read(apid, offset, &value);
        if (error) s.state = error == 1 ? S4g::TimedOut : S4g::ReadError;
        return !error;
    };
    auto identity = [&] {
        uint8_t type, sub;
        if (!byte(4, type) || !byte(5, sub)) return false;
        const uint32_t kind = (uint32_t(type) << 8) | sub;
        if (s.kind && s.kind != kind) return false;
        s.kind = kind;
        if (kind != 0x1c11) s.state = S4g::Type;
        return kind == 0x1c11;
    };
    unsigned delta = 0;
    auto ready = [&](unsigned index) {
        uint8_t status, enable;
        if (!byte(8, status)) return false;
        s.status |= uint32_t(status) << (8 * index);
        // Require VREG_READY, reject OCP, unknown high flags and
        // any enable pattern outside the observed software enable.
        if ((status & 0xe0) != 0x80) { s.state = S4g::NotReady; return false; }
        delta |= status ^ (s.status & 0xff);
        if ((delta & ~8u) || !byte(0x46, enable)) return false;
        s.enable = enable;
        if (enable != 0x80) s.state = S4g::NotReady;
        return enable == 0x80;
    };
    uint32_t pair = 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (!identity() || !ready(2 * pass)) return s;
        uint32_t current = 0;
        for (unsigned i = 0; i < 4; ++i) {
            uint8_t value;
            if (!byte(0x40 + i, value)) return s;
            current |= uint32_t(value) << (8 * i);
        }
        if (!ready(2 * pass + 1) || !identity() || (pass && current != pair)) return s;
        pair = current;
    }
    if (!same() || observerId(a, count, page, ours) != apid || !same()) return s;
    // A17 pm_v6g_s4 bounds. Linux v6.18 qcom-rpmh-regulator.c:846-857,
    // 1181-1187 specifies a 4 mV grid throughout this PM8550VS range.
    const auto valid = [](uint32_t mv) { return mv >= 1200 && mv <= 1352 && !(mv & 3); };
    if (!valid(pair & 0xffff) || !valid(pair >> 16)) { s.state = S4g::Range; return s; }
    s.requested = pair & 0xffff;
    s.applied = pair >> 16;
    // Keep bit 3 visible even on a mismatch. Its meaning is unconfirmed.
    s.state = s.requested != s.applied ? S4g::Mismatch : delta ? S4g::Bit3 : S4g::Stable;
    return s;
}
} // namespace nx_wcn
