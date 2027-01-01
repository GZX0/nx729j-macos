// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17: SPMI bus 0, EE0, PM8550B at SID 7. Read only REVID
// and the Type-C status page through an existing observer channel.
// No charger, PHY, VBUS override, PD or port-mode commands.
#pragma once
#include "NxWcnSpmi.h"

namespace nx_usb {
struct Sense {
    int32_t state;
    uint32_t model, kind, owner, sink, sm, misc;
};

// Optional interactive evidence only. Never publish these rejected values
// as part of the seven-word Sense or feed them to the VBUS/role logic.
struct SenseMismatch {
    const char *field = nullptr;
    uint32_t before = 0, after = 0;
    // On an SM mismatch only: the prior pass's closing MISC and this
    // pass's opening MISC. There is no closing read on the failed pass.
    bool smPair = false;
    uint8_t miscEnd1 = 0, miscStart2 = 0;
};

// Candidate indications for a diagnostic trace. Validate the exact
// TYPE:SUBTYPE and plugged/unplugged behaviour on NX729J first. These
// samples do not prove data role, a USB host, or an ongoing VBUS lease.
enum class PortSignal { Unknown, Sink5V, Safe0V };

namespace sense_detail {
// Linux a79543c1 drivers/mfd/qcom-spmi-pmic.c:22-26 (REVID TYPE),
// drivers/soc/qcom/socinfo.c:200 (PM8550B model 71), and
// arch/arm64/boot/dts/qcom/pm8550b.dtsi:35-60 (Type-C @ 0x2b00).
constexpr uint32_t model = 0x5147;
constexpr unsigned revision = 0x701, port = 0x72b, count = 768;

// mobstyle10-arch/BOOT.MXF.2.5.1@c60ac2f1da8da430f246da52f375e1d986e77349
// QcomPkg/Library/PmicLib/pmic_devices/common/src/periph_bitmap.h:107
// identifies PM8550B as Kohala. hw_module_type.h:37,134-141 identifies
// its charger TYPE 2 and SCPQ_PK_TYPEC SUBTYPE 0xae. Reject other pages
// before reading their status, even other charger subtypes.
constexpr uint32_t typeC = 0x02ae;
// BOOT.MXF.2.5.1@c60ac2f1 QcomPkg/Library/PmicLib/drivers/scpq/src/
// pm_scpq_typec.c:99-104. Kohala's MISC bit 2 reports VCONN overcurrent,
// independently of VBUS_ERROR (bit 4). Do not query SRC_STATUS on a fault.
constexpr uint32_t vconnOc = 1u << 2;
// The two complete sink states seen on the powered one-cable monitor.
// VSAFE5V (bit 5) is not a USBIN ADC reading. Never clear bits in a
// rejected measurement or apply this to a source or VBUS decision.
constexpr bool displaySm(uint32_t sm) { return sm==0x19 || sm==0x39; }
// Capture the first failed comparison at the point of use. In particular,
// do not reread volatile map, ownership or status words to log failures.
inline bool same(SenseMismatch *why, const char *field, uint32_t before, uint32_t after) {
    if (before == after) return true;
    if (why) *why = {field, before, after};
    return false;
}
inline bool layout(const br_arbiter &a, SenseMismatch *why = nullptr) {
    return same(why, "ee", 0, a.ee) && same(why, "core-present", 1, a.core != nullptr) &&
           same(why, "cnfg-present", 1, a.cnfg != nullptr) &&
           same(why, "version", 0x70000001, a.core[0]) &&
           same(why, "apids", count, a.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK);
}
struct Channel {
    int apid;
    uint32_t map, owner;
    bool valid(const br_arbiter &a, SenseMismatch *why = nullptr) const {
        const bool rev = ((map >> 8) & 0xfff) == revision;
        return same(why, rev ? "rev-map" : "port-map", map, a.core[BR_APID_MAP / 4 + apid]) &&
               same(why, rev ? "rev-owner" : "port-owner", owner, a.cnfg[BR_CNFG_OWNER / 4 + apid]);
    }
    bool find(const br_arbiter &a, unsigned page, SenseMismatch *why = nullptr, int prior = -1) {
        bool ours;
        apid = nx_wcn::observerId(a, count, page, ours);
        const bool rev = page == revision;
        if (apid < 0) {
            // observerId returns -1 for absent, -2 for ambiguous.
            if (why) *why = {rev ? "rev-apid" : "port-apid", uint32_t(prior), uint32_t(apid)};
            return false;
        }
        map = a.core[BR_APID_MAP / 4 + apid];
        owner = a.cnfg[BR_CNFG_OWNER / 4 + apid];
        return same(why, rev ? "rev-page" : "port-page", page, (map >> 8) & 0xfff) &&
               same(why, rev ? "rev-local" : "port-local", ours, (owner & 7) == a.ee);
    }
};
} // namespace sense_detail

// Live worker only. An exclusive, stable APID assignment is a
// prerequisite for reuse. Cache channel selection, never status.
struct SenseChannels {
    sense_detail::Channel revision{}, port{};
    bool initialized = false;
};

// The caller serializes the observer and holds the mappings. The read
// callback has br_read8 semantics (0 success, 1 timeout, other error).
// state 2: two identical samples. -1 layout, -2 APID missing/ambiguous,
// -3 timeout, -4 channel error, -5 model, -6 page type, -7 unstable.
// owner bits 0 and 1 show whether EE0 owns the REVID and Type-C write
// channels respectively. Reading does not require write ownership.
template<class Read>
[[nodiscard]] Sense sensePort(const br_arbiter &a, Read read, SenseChannels *channels = nullptr,
                              uint8_t *sourceStatus = nullptr, SenseMismatch *why = nullptr,
                              uint32_t *failedPpid = nullptr, SenseChannels *edge = nullptr) {
    using namespace sense_detail;
    if (failedPpid) *failedPpid = 0;
    if (edge) *edge = {};
    if (why) *why = {};
    if (sourceStatus) *sourceStatus = 0;
    Sense result{};
    result.state = -1;
    if (!layout(a)) return result;
    Channel rev{}, tc{};
    result.state = -2;
    const bool cached = channels && channels->initialized;
    if (cached) {
        rev = channels->revision;
        tc = channels->port;
        if (rev.apid < 0 || unsigned(rev.apid) >= count || tc.apid < 0 ||
            unsigned(tc.apid) >= count || rev.apid == tc.apid ||
            ((rev.map >> 8) & 0xfff) != revision || ((tc.map >> 8) & 0xfff) != port ||
            !rev.valid(a) || !tc.valid(a)) return result;
    } else if (!rev.find(a, revision) || !tc.find(a, port) || rev.apid == tc.apid) return result;
    result.owner = ((rev.owner & 7) == 0 ? 1u : 0u) | ((tc.owner & 7) == 0 ? 2u : 0u);
    result.state = -7;
    auto byte = [&](const Channel &channel, uint8_t offset, uint8_t &value) {
        if (!layout(a, why) || !channel.valid(a, why)) return false;
        const int error = read(channel.apid, offset, &value);
        if (error) {
            result.state = error == 1 ? -3 : -4;
            if (failedPpid) *failedPpid = (channel.map >> 8) & 0xfff;
        }
        return !error;
    };
    auto identity = [&](const Channel &channel, uint32_t &kind) {
        uint8_t type = 0, subtype = 0;
        if (!byte(channel, 4, type) || !byte(channel, 5, subtype)) return false;
        kind = (uint32_t(type) << 8) | subtype;
        return true;
    };
    uint8_t sink = 0, sm = 0, misc = 0, source = 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint32_t id, kind;
        if (!identity(rev, id) || (pass && !same(why, "model", result.model, id))) return result;
        result.model = id;
        if (id != model) { result.state = -5; return result; }
        if (!identity(tc, kind) || (pass && !same(why, "kind", result.kind, kind))) return result;
        result.kind = kind;
        if (kind != typeC) { result.state = -6; return result; }
        // Bracket the sink and voltage indications with the attach and
        // role register. Stop on any change, never retry a failed IO.
        // Only the interactive port reader requests SRC_STATUS. Keep the
        // boot, VBUS and Wi-Fi paths' access lists and seven-word ABI intact.
        uint8_t before = 0, after = 0, rp = 0, voltage = 0, rd = 0;
        if (!byte(tc, 0x0b, before) || (pass && !same(why, "misc", misc, before)) ||
            !byte(tc, 0x06, rp) || (pass && !same(why, "rp", sink, rp)) ||
            (sourceStatus && (before & (0x59u | vconnOc)) == 0x49 &&
             (!byte(tc, 0x08, rd) || (pass && !same(why, "src", source, rd)))) ||
            !byte(tc, 0x0a, voltage)) return result;
        if (pass && sm != voltage) {
            if (why) *why = {"sm", sm, voltage, true, misc, before};
            // Optional monitor reader only. Keep state=-7 even if the
            // second bracket closes. Save the channel identity solely to
            // reject remapping during an independent new observation.
            if (edge && why && !cached && sourceStatus && sink==2 &&
                (before==0xa9 || before==0xab) && displaySm(sm) && displaySm(voltage) &&
                byte(tc,0x0b,after) && same(why,"misc-end2",before,after) &&
                layout(a,why) && rev.valid(a,why) && tc.valid(a,why))
                *edge={rev,tc,true};
            return result;
        }
        if (!byte(tc, 0x0b, after) || !same(why, pass ? "misc-end2" : "misc-end1", before, after) ||
            !layout(a, why) || !rev.valid(a, why) || !tc.valid(a, why)) return result;
        sink = rp;
        source = rd;
        sm = voltage;
        misc = after;
    }
    // Recheck unique selection too. An additional competing APID can
    // appear without changing the previously selected APID's map word.
    if (!cached) {
        Channel revEnd{}, tcEnd{};
        if (!revEnd.find(a, revision, why, rev.apid) || !tcEnd.find(a, port, why, tc.apid) ||
            !same(why, "rev-apid", rev.apid, revEnd.apid) || !same(why, "port-apid", tc.apid, tcEnd.apid) ||
            !layout(a, why) || !rev.valid(a, why) || !tc.valid(a, why)) return result;
        if (channels) *channels = {rev, tc, true};
    }
    result.sink = sink;
    result.sm = sm;
    result.misc = misc;
    result.state = 2;
    if (sourceStatus) *sourceStatus = source;
    return result;
}

// Linux a79543c1 drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c
// lines 24-59, 276-290, 376-431. A normal sink attach has CC_ATTACHED,
// DEBOUNCE_DONE, VBUS_DETECT and one normal Rp. VSAFE5V is used by Linux
// after actively toggling a source rail, so it is not required for a
// passive sink connected to a PC. Reject source mode, VBUS error, VSAFE0V
// and USBIN_LT_LV. The generic water bit is retained in the report and
// does not override an attached, debounced sink sample on Kohala.
[[nodiscard]] inline PortSignal portSignal(const Sense &s) {
    if (s.state != 2 || s.model != sense_detail::model || s.kind != sense_detail::typeC ||
        s.sm > 255 || s.misc > 255 || (s.misc & sense_detail::vconnOc)) return PortSignal::Unknown;
    // 0x29/0x2b are the normal attached/debounced/VBUS states.
    // Ignore bit 7 here. On this PMIC it is a generic moisture-status
    // candidate, while the downstream moisture path exits once debounce
    // and attach are complete. Bit 4 is VBUS_ERROR and bit 6 is source mode.
    // Reject an all-zero SM sample as stale even though VBUS_DETECT is
    // present. Any lower state-machine bit or VSAFE5V is enough to show
    // that the PMIC returned a non-empty state word.
    if ((s.misc & 0x79) == 0x29 && !(s.sm & 0xc0) && (s.sm & 0x3f) &&
        (s.sink == 8 || s.sink == 4 || s.sink == 2)) return PortSignal::Sink5V;
    if (!s.misc && !s.sink && (s.sm & 0xe0) == 0xc0) return PortSignal::Safe0V;
    return PortSignal::Unknown;
}
} // namespace nx_usb
