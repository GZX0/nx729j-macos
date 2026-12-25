// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J reserved-memory nodes in dts/nx729j.dts. No mappings or PAS calls.
#pragma once
#include "QcomMdt.h"

namespace nx_adsp {
struct Region { uint64_t base, size; };
constexpr Region dtb = {0x9e980000, 0x80000};
constexpr Region dsp = {0x9ea00000, 0x4080000};
static_assert(dtb.base + dtb.size == dsp.base, "NX729J ADSP DTB boundary");
static_assert(dsp.base + dsp.size == 0xa2a80000, "NX729J ADSP boundary");

// Run on both parsed images before either one is authenticated. PAS reserves
// the rounded extent for relocatable images. The copy and BSS zeroing use
// each segment's actual position, including fixed-address segments.
inline bool fits(const QcomMdtImage &image, Region region) {
    if (!image.count || image.count > QCOM_MDT_MAX_SEGMENTS || image.min_address >= image.max_address) return false;
    if (image.relocatable && (image.max_address > UINT64_MAX - 0xfff || qcom_mdt_span(&image) > region.size)) return false;
    bool loaded = false;
    for (unsigned i = 0; i < image.count; ++i) {
        const QcomMdtSegment &s = image.segment[i];
        if (!s.load) continue;
        uint64_t offset = 0;
        if (!s.memory_size || s.file_size > s.memory_size ||
            qcom_mdt_place(&image, i, region.base, region.size, &offset) != QcomMdtOk) return false;
        loaded = true;
    }
    return loaded;
}
}  // namespace nx_adsp
