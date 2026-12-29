// SPDX-License-Identifier: BSD-2-Clause-Patent
// A17 cmd-db and RSC metadata only. No PMIC reads, voltage requests or enables.
#pragma once
#include "QcomRpmh.h"

namespace nx_wcn {
enum : unsigned { Arc = 3, Vrm = 4, Bcm = 5 };
// The first six are CNSS chip_cfg@1 in the existing kRails order. The next
// six protect PCIe PHY and UFS supplies. In particular smpg4 is also the
// UFS VCCQ parent and ldob15 also supplies the USB repeater and codec.
constexpr const char *resources[] = {
    "smpg5", "ldob15", "smpg2", "smpe4", "smpg4", "smpg6",
    "ldoe1", "ldoe3", "ldog1", "ldog3", "ldod1", "ldob17",
    "cx.lvl", "mx.lvl", "SN7",
};
constexpr unsigned resourceCount = sizeof resources / sizeof resources[0];

inline uint16_t word(const uint8_t *p) { return uint16_t(p[0] | uint16_t(p[1]) << 8); }

// qcom_cmd_db_find bounds-checks the first match. Also require a unique
// name in the expected slave table. BCM data is not an ARC level array:
// a zero high half of the 32-bit unit would end that array prematurely.
struct BcmData { uint32_t unit; uint16_t width; uint8_t vcd; };
// The eight single-digit results in kern.nxbat_plan follow linkNames.
enum class BcmCheck : uint8_t {
    Ok = 0, Missing = 1, Record = 2, Length = 3, Reserved = 4,
    Scale = 5, Address = 6, PreviewOnly = 7
};
constexpr unsigned onlineVcdLimit = 10; // Existing NX729J handoff policy.
struct BcmPreview {
    BcmCheck check = BcmCheck::Record;
    BcmData data{};
};

// The read-only preview can describe an otherwise valid out-of-policy
// domain. Its data is separate from the strictly checked output, and the
// return code for that entry remains QcomRpmhCorrupt.
inline int checkEntry(const uint8_t *db, size_t bytes, const char *name, unsigned kind,
                      BcmData *bcm = nullptr, BcmPreview *preview = nullptr) {
    if (preview) *preview = {};
    if (!db || bytes < 144 || !name) return QcomRpmhArgument;
    auto reject = [&](BcmCheck why) {
        if (preview) preview->check = why;
        return QcomRpmhCorrupt;
    };
    const bool acv = kind == Bcm && name[0] == 'A' && name[1] == 'C' && name[2] == 'V' && !name[3];
    const bool sh1 = kind == Bcm && name[0] == 'S' && name[1] == 'H' && name[2] == '1' && !name[3];
    BcmData found{};
    unsigned matches = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const uint8_t *slave = db + 8 + 16 * i;
        if (!word(slave)) break;
        const size_t start = 144u + word(slave + 2), count = word(slave + 6);
        if (start > bytes || count > (bytes - start) / 24) return QcomRpmhCorrupt;
        for (unsigned j = 0; j < count; ++j) {
            const uint8_t *entry = db + start + 24 * j;
            unsigned k = 0;
            while (k < 8 && name[k] && entry[k] == uint8_t(name[k])) ++k;
            if (k < 8 && name[k]) continue;
            while (k < 8 && !entry[k]) ++k;
            if (k != 8) continue;
            if (++matches != 1 || word(slave) != kind) return QcomRpmhCorrupt;
            const size_t length = word(entry + 20);
            if (kind == Arc && ((length & 1) || length > 2 * QCOM_RPMH_MAX_LEVELS)) return QcomRpmhCorrupt;
            if (kind != Bcm) continue;
            const size_t aux = 144u + word(slave + 4) + word(entry + 22);
            if (aux > bytes || length > bytes - aux) return QcomRpmhCorrupt;
            if (length < 8) return reject(BcmCheck::Length);
            // Linux v6.18 sm8550.c ACV and SH1 have masks 8 and 1. The mask
            // path in bcm-voter.c uses VCD grouping but never scales by
            // unit or width. Only accept the known struct bcm_db layout.
            if (bcm || preview || acv || sh1) {
                if (length != 8) return reject(BcmCheck::Length);
                if (db[aux + 7]) return reject(BcmCheck::Reserved);
                found = {word(db + aux) | uint32_t(word(db + aux + 2)) << 16, word(db + aux + 4), db[aux + 6]};
                if (acv || sh1) continue;
            }
            if (!(word(db + aux) | word(db + aux + 2)) || !word(db + aux + 4)) return reject(BcmCheck::Scale);
        }
    }
    if (!matches) {
        if (preview) preview->check = BcmCheck::Missing;
        return QcomRpmhMissing;
    }
    // Publish only after the entire table was checked for duplicate names.
    const bool blocked = found.vcd >= onlineVcdLimit;
    if (preview) *preview = {blocked ? BcmCheck::PreviewOnly : BcmCheck::Ok, found};
    if (blocked) return QcomRpmhCorrupt;
    if (bcm) *bcm = found;
    return QcomRpmhOk;
}

// Include aliases under vendor names outside the observed resources.
// ARC and BCM addresses are compared in full, unlike VRM register groups.
inline bool uniqueAddress(const uint8_t *db, size_t bytes, unsigned kind, uint32_t address) {
    if (!db || bytes < 144 || (kind != Arc && kind != Bcm) ||
        (address >> 16) != kind || (address & 3u)) return false;
    unsigned hits = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const uint8_t *slave = db + 8 + 16 * i;
        if (!word(slave)) break;
        const size_t start = 144u + word(slave + 2), count = word(slave + 6);
        if (start > bytes || count > (bytes - start) / 24) return false;
        for (unsigned j = 0; j < count; ++j) {
            const uint8_t *entry = db + start + 24 * j;
            const uint32_t addr = word(entry + 16) | uint32_t(word(entry + 18)) << 16;
            if (addr == address && ++hits > 1) return false;
        }
    }
    return hits == 1;
}

inline int checkDatabase(const uint8_t *db, size_t bytes, int32_t masks[3]) {
    masks[0] = masks[1] = masks[2] = 0;
    uint32_t addresses[resourceCount] = {};
    int firstError = 0;
    for (unsigned i = 0; i < resourceCount; ++i) {
        QcomRpmhResource r = {};
        const unsigned kind = i < 12 ? Vrm : i < 14 ? Arc : Bcm;
        int rc = qcom_cmd_db_find(db, bytes, resources[i], &r);
        if (!rc) rc = checkEntry(db, bytes, resources[i], kind);
        if (!rc && (((r.address >> 16) & 0xfu) != kind || (r.address & 3u))) rc = QcomRpmhCorrupt;
        if (!rc && kind == Arc) {
            // PCIe0 requests corner 0x100 on both ARC resources in A17.
            // qcom_rpmh_level_index clamps above the final corner.
            uint32_t index = 0;
            if (qcom_rpmh_level_index(&r, 0x100, &index) || r.levels[0] || r.levels[index] < 0x100)
                rc = QcomRpmhNoLevel;
            for (unsigned j = 1; j < r.level_count; ++j)
                if (r.levels[j] < r.levels[j - 1]) rc = QcomRpmhCorrupt;
        }
        if (!rc) {
            // Linux cmd_db_match_resource_addr compares VRM bits [19:4].
            // Voltage, enable and mode at +0/+4/+8 are one physical rail.
            addresses[i] = kind == Vrm ? r.address & 0xffff0u : r.address;
            for (unsigned j = 0; j < i; ++j) {
                if (addresses[j] != addresses[i]) continue;
                masks[j / 6] &= ~(1 << (j % 6));
                rc = QcomRpmhCorrupt;
            }
            if (kind == Vrm && (r.address & 15u)) rc = QcomRpmhCorrupt;
        }
        if (!rc) masks[i / 6] |= 1 << (i % 6);
        else if (!firstError) firstError = rc;
    }
    return firstError;
}

// Only S5G and S2G. Use the same address and alias checks on reads and votes.
inline bool wlanRoutes(const uint8_t *db, size_t bytes, uint32_t (&bases)[2]) {
    int32_t masks[3];
    if (bytes != 0x20000 || checkDatabase(db, bytes, masks)) return false;
    for (unsigned n = 0; n < 2; ++n) {
        QcomRpmhResource r{};
        if (qcom_cmd_db_find(db, bytes, resources[n * 2], &r)) return false;
        if (r.address >> 16 != Vrm) return false;
        bases[n] = r.address;
    }
    // Also reject aliases under names outside the 15 observed resources.
    // checkDatabase has already checked every slave's entry bounds.
    unsigned hits[2] = {};
    for (unsigned i = 0; i < 8; ++i) {
        const uint8_t *s = db + 8 + 16 * i;
        if (!word(s)) break;
        const uint8_t *entry = db + 144 + word(s + 2);
        for (unsigned j = 0; j < word(s + 6); ++j, entry += 24) {
            const uint32_t addr = word(entry + 16) | uint32_t(word(entry + 18)) << 16;
            for (unsigned n = 0; n < 2; ++n) {
                if (((bases[n] ^ addr) & 0xffff0u) != 0) continue;
                // Linux qcom-rpmh-regulator.c: an enable-only XOB slot
                // (type 2) may not respond to voltage or mode requests.
                const size_t at = 144u + word(s + 4) + word(entry + 22);
                const size_t len = word(entry + 20);
                if (len < 4 || at > bytes || len > bytes - at || (db[at] & 15) != 1) return false;
                ++hits[n];
            }
        }
    }
    return hits[0] == 1 && hits[1] == 1;
}

// The previous sheng WLAN path uses active TCS0. This instantaneous state
// does not establish ownership or indicate which supplies are powered.
inline int tcs0(const volatile uint32_t *rsc, unsigned base) {
    const uint32_t version = rsc[0];
    if (((version >> 16) & 255) != 3) return -1;
    const auto layout = qcom_rsc_layout(version);
    const bool idle = rsc[(base + layout.status) / 4] & 1u;
    const bool enabled = rsc[(base + layout.cmd_enable) / 4] != 0;
    const bool pending = rsc[(base + layout.irq_status) / 4] & 1u;
    return int(idle) | (int(enabled) << 1) | (int(pending) << 2);
}
}  // namespace nx_wcn
