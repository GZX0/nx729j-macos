// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 LPASS and SCM peak-bandwidth requirements, computed on a cmd-db
// copy. The command addresses belong to cmd-db, not to CPU MMIO.
#pragma once
#include "NxWcnRails.h"

namespace nx_adsp {
// Linux v6.18 interconnect/qcom/sm8550.c and bcm-voter.c. LPASS and
// SCM have different initiators but share the LLCC and EBI tail. With
// avg=0 the shared requirement is the maximum peak, not two summed votes.
enum Link : unsigned { LP0, SH0, MC0, ACV, CE0, SN3, SN0, SH1, LinkCount };
constexpr const char *linkNames[LinkCount] = {"LP0", "SH0", "MC0", "ACV", "CE0", "SN3", "SN0", "SH1"};

inline uint64_t dividePeak(uint64_t value, uint32_t divisor) {
    return value && value < divisor ? 1 : value / divisor;
}

// One active peak request, in interconnect units (kB/s). Does not model
// release, keepalive or existing bandwidth users. Neither mask takes units.
inline unsigned peakY(unsigned i, const nx_wcn::BcmData &data, uint32_t peak) {
    if (!peak || i >= LinkCount) return 0;
    if (i == ACV) return 8;
    if (i == SH1) return 1;
    if (!data.width || !data.unit) return 0;
    const unsigned bus = i == MC0 ? 4 : i == CE0 ? 8 : 16;
    const uint64_t scaled = dividePeak(uint64_t(peak) * data.width, bus);
    const uint64_t y = dividePeak(scaled * 1000, data.unit);
    return y > 0x3fff ? 0x3fff : unsigned(y);
}

struct Plan {
    static constexpr int xoOn = 3; // clk-rpmh.c, bi_tcxo_div2 / bi_tcxo_div2_ao
    // -1 unavailable. Show both the vendor request and mainline proxy
    // index. The generic ARC helper clamps above maximum, so check again.
    int xo, vendor[2], maximum[2];
    struct LinkData { int y, vcd; } link[LinkCount];
    nx_wcn::BcmCheck check[LinkCount];
    uint32_t arcAddress[3]{}; // XO, LCX, LMX
    uint32_t linkAddress[LinkCount]{};

    // On NX729J MAX_VCD is a batch bound, not the largest legal
    // identifier. Only the full layout observed on this board can
    // resolve a high-label warning from the shared cmd-db decoder.
    bool boardDomains() const {
        constexpr uint8_t domains[] = {10, 1, 0, 12, 6, 3, 3, 1};
        static_assert(sizeof domains == LinkCount, "check all LPASS and SCM links");
        for (unsigned i = 0; i < LinkCount; ++i)
            if (link[i].vcd != domains[i]) return false;
        return true;
    }
    void rail(unsigned i, const QcomRpmhResource &resource, int index) {
        maximum[i] = index;
        uint32_t id = 0;
        if (index > 0 && !qcom_rpmh_level_index(&resource, 0x180, &id) && resource.levels[id] >= 0x180)
            vendor[i] = int(id);
    }
    int inspectLink(const uint8_t *db, size_t bytes, unsigned i) {
        using Check = nx_wcn::BcmCheck;
        if (i >= LinkCount) return QcomRpmhArgument;
        link[i] = {-2, -1};
        linkAddress[i] = 0;
        check[i] = Check::Record;
        QcomRpmhResource resource{};
        const char *name = linkNames[i];
        int rc = qcom_cmd_db_find(db, bytes, name, &resource);
        if (rc) {
            if (rc == QcomRpmhMissing) {
                link[i].y = -1;
                check[i] = Check::Missing;
            }
            return rc;
        }
        nx_wcn::BcmPreview preview{};
        rc = nx_wcn::checkEntry(db, bytes, name, nx_wcn::Bcm, nullptr, &preview);
        check[i] = preview.check;
        if (rc && preview.check != Check::PreviewOnly) return rc;
        // Reject aliases even when the other name is outside both routes.
        if (!nx_wcn::uniqueAddress(db, bytes, nx_wcn::Bcm, resource.address)) {
            check[i] = Check::Address;
            return QcomRpmhCorrupt;
        }
        link[i] = {int(peakY(i, preview.data, UINT32_MAX)), int(preview.data.vcd)};
        linkAddress[i] = resource.address;
        return rc; // No single record establishes the board grouping.
    }
};
} // namespace nx_adsp
