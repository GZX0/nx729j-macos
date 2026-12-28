// SPDX-License-Identifier: MIT
// The two test wrappers call the actual AIR entry points with an explicit
// grid position. Only the test runner retargets the code for host execution.
#include "../NxLandscape.h"
#include "RotationLayout.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NX_REAL_HALF_CODES
#include "NativeHalfCodes.h"
#endif

extern "C" void test_bgra(const void *, void *, const uint32_t *, uint32_t, uint32_t);
extern "C" void test_convert(const void *, void *, const uint32_t *, const uint32_t *, uint32_t, uint32_t);

namespace {
constexpr unsigned W = nxland::panelW, H = nxland::panelH, pad = 32;
constexpr uint32_t sentinel = 0x5ad3e1c7;
alignas(64) uint32_t output[(W + 17) * (H + 8) + 2 * pad], reference[(W + 17) * (H + 8) + 2 * pad];
alignas(64) uint32_t source[(H * 2 + 16) * W];
uint32_t lut[65536];
uint8_t cpuLut[32768];

void makeTable(bool encoded) {
    for (unsigned i = 0; i < 65536; ++i) {
#ifdef NX_REAL_HALF_CODES
        lut[i] = native_half::code(uint16_t(i), encoded);
#else
        // Two different synthetic tables exercise all indices offline.
        // As in NativeHalfCodes, negatives and NaNs map to zero.
        lut[i] = i > 0x7c00 ? 0 : i == 0x7c00 ? 255 : ((i * (encoded ? 19u : 13u)) >> 3) & 255;
#endif
        if (i < 32768) cpuLut[i] = uint8_t(lut[i]);
    }
}

template<unsigned width, unsigned height>
void run(unsigned format, bool padded) {
    const bool half = format != 0;
    const unsigned ss = (width + (padded ? 7u : 0u)) * (half ? 2 : 1);
    const unsigned ds = W + (padded ? 17 : 0);
    alignas(16) const uint32_t params[] = {width, height, ss, ds};
    const uint32_t rect[] = {0, 0, width, height};
    if (half) makeTable(format == 2);
    // Use coordinate-dependent source words and non-constant alpha.
    for (unsigned i = 0; i < height * ss; ++i)
        source[i] = (i * 0x9e3779b1u) ^ (i >> 3);
    for (unsigned i = 0; i < sizeof(output) / sizeof(*output); ++i) output[i] = reference[i] = sentinel;
    const bool ok = nxland::blit<width, height>(
        reference + pad, uint64_t(ds) * H * 4, ds * 4, source, uint64_t(ss) * height * 4, ss * 4,
        rect, rect, half, half ? cpuLut : nullptr);
    assert(ok);
    // Run the actual 16x8 grid, including the four masked threads at the
    // right edge. Include an extra group of rows to test the lower guard.
    for (unsigned y = 0; y < H + 8; ++y)
        for (unsigned x = 0; x < ((W + 15) / 16) * 16; ++x) {
            if (half) test_convert(source, output + pad, lut, params, x, y);
            else test_bgra(source, output + pad, params, x, y);
        }
    if (memcmp(output, reference, sizeof output)) {
        for (unsigned i = 0; i < sizeof(output) / sizeof(*output); ++i)
            if (output[i] != reference[i]) {
                fprintf(stderr, "word %u expected %08x got %08x\n", i, reference[i], output[i]);
                abort();
            }
    }
    printf("PASS %ux%u format=%u pitch=%u/%u words\n", width, height, format, ss, ds);
}

void rejectInvalid() {
    struct Layout { const void *base; size_t bytes, stride; unsigned width, height; };
    const Layout full{reinterpret_cast<const void *>(0x10000000), 0x1000000, 9984, 2480, 1116};
    const Layout panel{reinterpret_cast<const void *>(0x12000000), 0x1000000, 4480, 1116, 2480};
    assert(nx_rotation::valid(full,panel,false,16384));
    assert(!nx_rotation::valid(full,panel,true,16384));
    Layout test = full;
    test.stride *= 2; test.bytes *= 2;
    assert(nx_rotation::valid(test,panel,true,16384));
    test.bytes += 16384;
    assert(!nx_rotation::valid(test,panel,true,16384));
    test = full; test.width = 1760; test.height = 792;
    assert(!nx_rotation::valid(test,panel,false,16384));
    test = full; test.base = panel.base;
    assert(!nx_rotation::valid(test,panel,false,16384));
    test = full; test.bytes = 65536;
    assert(!nx_rotation::valid(test,panel,false,16384));
    test = full; test.stride |= 1;
    assert(!nx_rotation::valid(test,panel,false,16384));
    test = full; test.base = reinterpret_cast<const void *>(UINTPTR_MAX - 16383);
    assert(!nx_rotation::valid(test,panel,false,16384));
    alignas(16) const uint32_t invalid[][4] = {
        {W, H, 5000, W}, {1760, W, 5000, W}, {H, 792, 5000, W},
        {0, 0, 1, 1}, {H, W, H - 1, W}, {1760, 792, 3520, W - 1},
    };
    for (const auto &p : invalid) {
        test_bgra(nullptr, nullptr, p, 0, 0);
        test_convert(nullptr, nullptr, nullptr, p, 0, 0);
    }
    alignas(16) const uint32_t shortHalf[] = {1760, 792, 3518, W};
    alignas(16) const uint32_t oddHalf[] = {1760, 792, 3521, W};
    test_convert(nullptr, nullptr, nullptr, shortHalf, 0, 0);
    test_convert(nullptr, nullptr, nullptr, oddHalf, 0, 0);
    alignas(16) const uint32_t ok[] = {1760, 792, 3520, W};
    test_bgra(nullptr, nullptr, ok, W, 0);
    test_convert(nullptr, nullptr, nullptr, ok, 0, H);
}
} // namespace

int main() {
    rejectInvalid();
    for (unsigned format = 0; format < 3; ++format)
        for (unsigned padded = 0; padded < 2; ++padded) {
            run<nxland::largeW, nxland::largeH>(format, padded);
            run<H, W>(format, padded);
        }
    return 0;
}
