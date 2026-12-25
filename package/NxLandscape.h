// SPDX-License-Identifier: BSD-2-Clause-Patent
// The RM692H0 stays in its firmware mode. Route a single landscape
// compositor layer to that portrait GOP with the USB port on the right.
#pragma once
#include <stdint.h>

namespace nxland {
constexpr unsigned panelW = 1116, panelH = 2480;
constexpr unsigned largeW = 1760, largeH = 792;
static_assert(panelH * largeH == panelW * largeW, "preserve the panel aspect ratio");

inline bool fits(uint64_t bytes, uint64_t stride, uint64_t row, uint64_t rows) {
    return row && rows && row <= stride && row <= bytes && rows - 1 <= (bytes - row) / stride;
}

inline uint32_t pixel(const uint8_t *address, bool half, const uint8_t *table) {
    if (!half) return *reinterpret_cast<const uint32_t *>(address);
    const auto *rgba = reinterpret_cast<const uint16_t *>(address);
    const uint32_t r = rgba[0] < 32768 ? table[rgba[0]] : 0;
    const uint32_t g = rgba[1] < 32768 ? table[rgba[1]] : 0;
    const uint32_t b = rgba[2] < 32768 ? table[rgba[2]] : 0;
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

// Input rectangles use [x,y,width,height]. Validate the entire operation
// before touching device memory. Neither source nor destination is tightly
// packed on every firmware build. Never copy the padding at the end of a row.
template<unsigned width = largeW, unsigned height = largeH>
inline bool blit(volatile void *dst, uint64_t dstBytes, uint64_t dstStride,
                 const void *src, uint64_t srcBytes, uint64_t srcStride,
                 const uint32_t *s, const uint32_t *d, bool half, const uint8_t *table) {
    const unsigned bpp = half ? 8u : 4u;
    if (!dst || !src || !s || !d || (half && !table) ||
        ((reinterpret_cast<uintptr_t>(dst) | dstStride) & 3u) ||
        ((reinterpret_cast<uintptr_t>(src) | srcStride) & (bpp - 1)) ||
        !s[2] || !s[3] || !d[2] || !d[3] ||
        d[0] >= width || d[1] >= height || d[2] > width - d[0] || d[3] > height - d[1] ||
        uint64_t(s[0]) + s[2] > 16384 || uint64_t(s[1]) + s[3] > 16384 ||
        !fits(dstBytes, dstStride, panelW * 4u, panelH) ||
        !fits(srcBytes, srcStride, uint64_t(s[0] + s[2]) * bpp, uint64_t(s[1]) + s[3])) return false;

    // A small transpose tile keeps source fetches in cacheable row order
    // and all GOP stores sequential within each run. Pixel centres map to
    // the same axes as the GT9916R (logical X = panel Y, Y = inverted X).
    constexpr unsigned columns = 16, rows = 8;
    static_assert(panelH % rows == 0, "whole groups of panel rows");
    const bool full = !s[0] && !s[1] && s[2] == width && s[3] == height &&
                      !d[0] && !d[1] && d[2] == width && d[3] == height;
    auto *to = static_cast<volatile uint8_t *>(dst);
    const auto *from = static_cast<const uint8_t *>(src);
    uint32_t tile[rows][columns];
    for (unsigned py = 0; py < panelH; py += rows) {
        unsigned xBytes[rows];
        for (unsigned j = 0; j < rows; ++j) {
            const unsigned x = (2 * (py + j) + 1) * width / (2 * panelH);
            xBytes[j] = full ? x * bpp : x - d[0] < d[2] ?
                (s[0] + (x - d[0]) * s[2] / d[2]) * bpp : UINT32_MAX;
        }
        for (unsigned px = 0; px < panelW; px += columns) {
            const unsigned count = panelW - px < columns ? panelW - px : columns;
            for (unsigned i = 0; i < count; ++i) {
                const unsigned y = height - 1 - (2 * (px + i) + 1) * height / (2 * panelW);
                const uint8_t *row = nullptr;
                if (full) row = from + y * srcStride;
                else if (y - d[1] < d[3]) row = from + (s[1] + (y - d[1]) * s[3] / d[3]) * srcStride;
                for (unsigned j = 0; j < rows; ++j)
                    tile[j][i] = row && xBytes[j] != UINT32_MAX ?
                        pixel(row + xBytes[j], half, table) : 0xff000000u;
            }
            for (unsigned j = 0; j < rows; ++j) {
                auto *out = reinterpret_cast<volatile uint32_t *>(to + (py + j) * dstStride) + px;
                for (unsigned i = 0; i < count; ++i) out[i] = tile[j][i];
            }
        }
    }
    return true;
}
} // namespace nxland
