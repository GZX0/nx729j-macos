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

// Additional checks for the split modem: files in the read-only preflight.
// Zero-filled gaps are legal. Each nonempty piece must have a distinct
// range in the joined file, including the header and the single hash piece.
// Reading both ends checks accessibility, not the contents or signature.
inline int inspect(const QcomMdtImage &image, Region region, QcomMdtRead read, void *context) {
    if (!fits(image, region)) return QcomMdtOutside;
    if (image.hash <= 0 || unsigned(image.hash) >= image.count || !image.segment[image.hash].file_size)
        return QcomMdtNoHash;
    if (!image.header_size || image.header_size > 65536 || image.segment[0].file_offset ||
        image.segment[0].file_size != image.header_size || image.segment[0].load) return QcomMdtBadHeaders;
    for (unsigned i = 0; i < image.count; ++i) {
        const auto &a = image.segment[i];
        if (((a.flags & QCOM_MDT_TYPE_MASK) == QCOM_MDT_TYPE_HASH) != (i == unsigned(image.hash)))
            return QcomMdtBadHeaders;
        if (a.file_size && (a.file_offset > image.file_size || a.file_size > image.file_size - a.file_offset ||
                            a.file_size > region.size)) return QcomMdtOutside;
        for (unsigned j = 0; j < i; ++j) {
            const auto &b = image.segment[j];
            if (a.file_size && b.file_size && a.file_offset < b.file_offset + b.file_size &&
                b.file_offset < a.file_offset + a.file_size) return QcomMdtBadHeaders;
            if (a.load && b.load && a.address < b.address + b.memory_size &&
                b.address < a.address + a.memory_size) return QcomMdtBadHeaders;
        }
    }
    for (unsigned i = 0; i < image.count; ++i) {
        const auto &s = image.segment[i];
        if (!s.file_size) continue;
        uint8_t byte;
        int rc = read(context, s.file_offset, &byte, 1);
        if (!rc && s.file_size > 1) rc = read(context, s.file_offset + s.file_size - 1, &byte, 1);
        if (rc) return rc;
    }
    return QcomMdtOk;
}
}  // namespace nx_adsp
