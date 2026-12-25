// SPDX-License-Identifier: BSD-2-Clause-Patent
// Check the real panel dimensions against an independent output-pixel oracle.
#include "../package/NxLandscape.h"
#include "../package/NxScreenReport.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr unsigned W = 1760, H = 792, PW = 1116, PH = 2480;
constexpr unsigned srcPitch = 1776, dstPitch = 1120, guard = 32;
constexpr uint64_t srcBytes = ((H - 1) * srcPitch + W) * 4;
constexpr uint64_t dstBytes = ((PH - 1) * dstPitch + PW) * 4;
constexpr uint32_t full[] = {0, 0, W, H};
constexpr uint32_t sentinel = 0x5a5a5a5a;
alignas(64) uint32_t buffer[guard + PH * dstPitch + guard];
alignas(64) uint32_t bgra[H * srcPitch];
uint32_t *const panel = buffer + guard;

// The two coordinates and the non-opaque alpha must all survive a BGRA copy.
uint32_t pattern(unsigned x, unsigned y) { return 0x34000000u | (y << 12) | x; }

// Feed a synthetic GT9916R contact at the centre of every physical pixel.
// Read the expected desktop coordinates back from the actual scanned image.
// The normalized HID range includes both edges. Quantization can put a
// contact just across a nearest-neighbour boundary on the enlarged desktop.
void checkTouch(unsigned width, unsigned height, unsigned tolerance) {
    nxscreen::Router router;
    uint8_t report[nxscreen::bytes] = {};
    for (unsigned py = 0; py < PH; ++py) {
        for (unsigned px = 0; px < PW; ++px) {
            const nxgoodix::Point point{uint16_t(px * 16 + 8), uint16_t(py * 16 + 8), 0};
            assert(router.update(&point, 1, report, true));
            assert(report[0] == 1 && report[1] == 7 && report[2] == 1);
            const unsigned x = nxgoodix::le16(report + 3) * width / 32768;
            const unsigned y = nxgoodix::le16(report + 5) * height / 32768;
            const uint32_t pixel = panel[py * dstPitch + px];
            const unsigned expectedX = pixel & 4095, expectedY = (pixel >> 12) & 4095;
            assert(x <= expectedX + tolerance && expectedX <= x + tolerance);
            assert(y <= expectedY + tolerance && expectedY <= y + tolerance);
        }
    }
    assert(router.update(nullptr, 0, report, true) && !router.active());
}

struct Call {
    volatile void *out = panel;
    uint64_t size = dstBytes, stride = dstPitch * 4;
    const void *src = bgra;
    uint64_t length = srcBytes, pitch = srcPitch * 4;
    const uint32_t *from = full, *to = full;
    bool half = false;
    const uint8_t *table = nullptr;
    bool run() const {
        return nxland::blit(out, size, stride, src, length, pitch, from, to, half, table);
    }
    void reject() const {
        assert(!run());
        for (uint32_t word : buffer) assert(word == sentinel);
    }
};

template <class Sample>
void check(const Call &call, Sample sample) {
    memset(buffer, 0x5a, sizeof buffer);
    assert(call.run());
    const auto *s = call.from, *d = call.to;
    for (unsigned py = 0; py < PH; ++py) {
        const unsigned x = (2 * py + 1) * W / (2 * PH);
        for (unsigned px = 0; px < PW; ++px) {
            const unsigned y = H - 1 - (2 * px + 1) * H / (2 * PW);
            uint32_t expected = 0xff000000;
            if (x >= d[0] && x < d[0] + d[2] && y >= d[1] && y < d[1] + d[3]) {
                const unsigned sx = s[0] + (x - d[0]) * s[2] / d[2];
                const unsigned sy = s[1] + (y - d[1]) * s[3] / d[3];
                expected = sample(sx, sy);
            }
            const uint32_t got = panel[py * dstPitch + px];
            if (got != expected) {
                fprintf(stderr, "panel (%u,%u), desktop (%u,%u): got %08x, expected %08x\n",
                        px, py, x, y, got, expected);
                abort();
            }
        }
        for (unsigned px = PW; px < dstPitch; ++px) assert(panel[py * dstPitch + px] == sentinel);
    }
    for (unsigned i = 0; i < guard; ++i) {
        assert(buffer[i] == sentinel);
        assert(panel[PH * dstPitch + i] == sentinel);
    }
}

void checkBgra() {
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < srcPitch; ++x) bgra[y * srcPitch + x] = pattern(x, y);
    Call c;
    check(c, pattern);
    checkTouch(W, H, 1);
    assert(panel[0] == pattern(0, H - 1));
    assert(panel[PW - 1] == pattern(0, 0));
    assert(panel[(PH - 1) * dstPitch] == pattern(W - 1, H - 1));
    assert(panel[(PH - 1) * dstPitch + PW - 1] == pattern(W - 1, 0));

    const uint32_t crop[] = {17, 13, 1511, 692}, window[] = {123, 99, 1177, 333};
    c.from = crop;
    c.to = window;
    c.length = ((crop[1] + crop[3] - 1) * srcPitch + crop[0] + crop[2]) * 4;
    check(c, pattern);
    const uint32_t last[] = {W - 1, H - 1, 1, 1};
    c.from = c.to = last;
    c.length = srcBytes;
    check(c, pattern);
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < srcPitch; ++x) assert(bgra[y * srcPitch + x] == pattern(x, y));
}

void checkHalf() {
    // RGBA half bits, low component first. Vary alpha, signed values, NaN,
    // infinity and channel positions. The lookup values are intentionally distinct.
    static uint8_t table[32768];
    table[0x3400] = 17; table[0x3800] = 82; table[0x3c00] = 255; table[0x7c00] = 255;
    const uint64_t pixels[] = {
        0, 0, 0, 0, 0,
        0, 0x00003c0038003400ull, 0x3c0034003c003800ull, 0xbc00380034003c00ull, 0,
        0, 0x7c00bc003800b400ull, 0x00007c007e003400ull, 0xffff3400b800bc00ull,
    };
    const uint32_t expected[2][3] = {{0xff1152ff, 0xff52ff11, 0xffff1152},
                                     {0xff005200, 0xff1100ff, 0xff000011}};
    const uint32_t from[] = {1, 1, 3, 2}, to[] = {73, 111, 1387, 620};
    Call c;
    c.src = pixels; c.length = sizeof pixels; c.pitch = 5 * 8;
    c.from = from; c.to = to; c.half = true; c.table = table;
    check(c, [&](unsigned x, unsigned y) { return expected[y - 1][x - 1]; });
    memset(buffer, 0x5a, sizeof buffer);
    --c.length;
    c.reject();
    ++c.length;
    c.table = nullptr;
    c.reject();
}

void checkInvalid() {
    memset(buffer, 0x5a, sizeof buffer);
    Call c;
    c.out = nullptr; c.reject();
    c = {}; c.src = nullptr; c.reject();
    c = {}; c.from = nullptr; c.reject();
    c = {}; c.to = nullptr; c.reject();
    c = {}; c.out = reinterpret_cast<uint8_t *>(panel) + 1; c.reject();
    c = {}; c.src = reinterpret_cast<uint8_t *>(bgra) + 2; c.reject();
    c = {}; --c.stride; c.reject();
    c = {}; --c.pitch; c.reject();
    c = {}; --c.size; c.reject();
    c = {}; --c.length; c.reject();
    c = {}; c.stride = (PW - 1) * 4; c.reject();
    c = {}; c.pitch = (W - 1) * 4; c.reject();
    constexpr uint32_t bad[][4] = {
        {0, 0, 0, 1}, {0, 0, 1, 0}, {UINT32_MAX, 0, 2, 1}, {0, UINT32_MAX, 1, 2},
        {0, 0, UINT32_MAX, 1}, {0, 0, 1, UINT32_MAX}
    };
    for (const auto &rect : bad) {
        c = {}; c.from = rect; c.reject();
        c = {}; c.to = rect; c.reject();
    }
    const uint32_t right[] = {W - 1, 0, 2, 1}, bottom[] = {0, H - 1, 1, 2};
    c = {}; c.to = right; c.reject();
    c = {}; c.to = bottom; c.reject();
    c = {}; c.from = bottom; c.reject();
    // Wrapped row offsets could look in-bounds if checked after multiplication.
    const uint32_t threeRows[] = {0, 0, 1, 3};
    c = {}; c.from = threeRows; c.pitch = UINT64_C(1) << 63; c.reject();
    c = {}; c.stride = (UINT64_MAX / (PH - 1) + 4) & ~UINT64_C(3); c.reject();
}
void checkNative() {
    // A rotated native BGRA desktop must preserve every pixel exactly once.
    constexpr uint32_t rect[] = {0, 0, PH, PW};
    static uint32_t native[PW][PH];
    for (unsigned y = 0; y < PW; ++y)
        for (unsigned x = 0; x < PH; ++x) native[y][x] = pattern(x, y);
    memset(buffer, 0x5a, sizeof buffer);
    assert((nxland::blit<PH, PW>(panel, dstBytes, dstPitch * 4, native, sizeof native, PH * 4,
                                 rect, rect, false, nullptr)));
    checkTouch(PH, PW, 0);
    for (unsigned py = 0; py < PH; ++py) {
        for (unsigned px = 0; px < PW; ++px)
            assert(panel[py * dstPitch + px] == native[PW - 1 - px][py]);
        for (unsigned px = PW; px < dstPitch; ++px) assert(panel[py * dstPitch + px] == sentinel);
    }
}
}  // namespace

int main() {
    checkNative();
    checkBgra();
    checkHalf();
    checkInvalid();
}
