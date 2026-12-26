// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbSelect.h"
#include <assert.h>
#include <string.h>

using namespace nx_usb::dma;
static uint32_t regs[0xd0000 / 4], seen[0xd0000 / 4];
static unsigned epoch, reads;
static constexpr unsigned smr(unsigned n) { return 0x800 + n * 4; }
static constexpr unsigned s2cr(unsigned n) { return 0xc00 + n * 4; }
static constexpr unsigned cbar(unsigned n) { return 0x1000 + n * 4; }
static constexpr unsigned cba2r(unsigned n) { return 0x1800 + n * 4; }
static uint32_t &at(unsigned off) {
    assert(!(off & 3) && off < sizeof regs);
    return regs[off / 4];
}
static unsigned cb(unsigned n) { return ((2u << ((at(0x24) >> 28) & 7)) + n) * 4096; }
static bool touched(unsigned off) { return seen[off / 4] == epoch; }
static void reset() {
    memset(regs, 0, sizeof regs);
    at(0) = 0x400;
    at(0x20) = 0x4b001e08; // eight slots, 15-bit IDs, no AArch32
    at(0x24) = 0x30000008; // 16 pages + eight context banks
    at(0x28) = 0x1022;
}

// Treat a duplicate access, an unknown register or a retry as a defect.
static Selection probe(int expected, unsigned fail = 0) {
    ++epoch;
    reads = 0;
    const Selection r = selectStream([&](uint32_t off, uint32_t &word) {
        assert(!fail || reads < fail);
        const uint32_t value = at(off);
        assert(!touched(off));
        seen[off / 4] = epoch;
        if (reads < 4) {
            const unsigned header[]{0, 0x20, 0x24, 0x28};
            assert(off == header[reads]);
        } else {
            unsigned slots = at(0x20) & 255, banks = at(0x24) & 255;
            if (off >= cb(0)) {
                const unsigned bank = (off - cb(0)) / 4096, reg = off & 4095;
                assert(bank < banks && bank >= ((at(0x24) >> 16) & 255));
                assert(!reg || reg == 0x58 || reg == 0x8f0 || reg == 0x7f4 ||
                       reg == 0x24 || reg == 0x2c || reg == 0x30 || reg == 0x34);
            } else {
                assert((off >= smr(0) && off < smr(slots)) ||
                       (off >= s2cr(0) && off < s2cr(slots)) ||
                       (off >= cbar(0) && off < cbar(banks)) ||
                       (off >= cba2r(0) && off < cba2r(banks)));
            }
        }
        word = ++reads == fail ? UINT32_MAX : value;
        return reads != fail;
    });
    assert(r.state == expected && (!fail || reads == fail));
    assert(r.control == (fail == 1 ? 0 : at(0)));
    assert(r.id0 == (fail && fail <= 2 ? 0 : at(0x20)));
    assert(r.id1 == (fail && fail <= 3 ? 0 : at(0x24)));
    assert(r.id2 == (fail && fail <= 4 ? 0 : at(0x28)));
    if (expected == 2) {
        assert(r.slot < (at(0x20) & 255) && !r.smr && !at(smr(r.slot)));
        assert(r.s2cr == at(s2cr(r.slot)) && (!r.s2cr || r.s2cr == 0x20000));
        assert(r.bank && r.bank + 1 < (at(0x24) & 255) && r.asid && r.asid < 256);
        const unsigned required[]{cbar(r.bank), cba2r(r.bank), cb(r.bank),
                                  cb(r.bank) + 0x58, cb(r.bank) + 0x8f0, cb(r.bank) + 0x7f4};
        for (unsigned off : required)
            if (off == cb(r.bank) + 0x8f0 && (at(0x20) & (1u << 26))) assert(!touched(off));
            else assert(touched(off) && !at(off));
    } else if (expected != -4) {
        assert(!r.slot && !r.bank && !r.asid && !r.smr && !r.s2cr);
    }
    return r;
}

static void geometry() {
    const unsigned bad[][2] = {
        {0, 0}, {0, 0x401}, {0, 0x408}, {0x20, 0x08000001}, {0x20, 0x40000001},
        {0x20, 0x4c000001}, {0x20, 0x48000101}, {0x20, 0x48000000}, {0x20, 0x48000081},
        {0x24, 0x80000008}, {0x24, 2}, {0x24, 129}, {0x24, 0x70000008},
        {0x24, 0x60000051}, {0x24, 0x00090008}, {0x28, 0}, {0x28, 0x1061}, {0x28, 0x1016}
    };
    for (const auto &item : bad) {
        reset();
        at(item[0]) = item[1];
        probe(-3);
        assert(reads == 4);
    }
    reset();
    at(0x24) = 0x60000050; // last legal 4K page ends at 0xd0000
    assert(probe(2).bank == 1 && touched(cb(79)));
    at(0x24) = 0x00020003; // only stage-2 banks and the reserved last bank
    probe(-6);
    assert(!touched(cb(0)) && !touched(cb(1)) && !touched(cb(2)));
}

static void wireCapture() {
    reset();
    // Only the four global registers are measured. Remaining registers
    // simulate a free slot, an occupied bank and a masked conflict.
    at(0) = 0x2c0406;
    at(0x20) = 0x4c017e69;
    at(0x24) = 0x60000046;
    at(0x28) = 0x5111;
    at(smr(0)) = 0x80000060;
    at(s2cr(0)) = 1;
    at(cb(2) + 0x8f0) = UINT32_MAX;
    const auto r = probe(2);
    assert(r.slot == 1 && r.bank == 2 && r.asid == 1 && touched(smr(104)));
    for (unsigned i = 0; i < 70; ++i) assert(!touched(cb(i) + 0x8f0));
    at(smr(104)) = 0x803f0041;
    assert(probe(-4).slot == 104);
    assert(!touched(cb(2)));
    // No admission of adjacent ATOSNS implementations.
    const unsigned offsets[] = {0, 0x20, 0x24, 0x28};
    for (auto off : offsets) {
        at(off) ^= 1;
        probe(-3);
        assert(reads == 4);
        at(off) ^= 1;
    }
}

static void aliases() {
    reset();
    at(s2cr(6)) = 2;
    for (unsigned mask = 0; mask <= 0x7fff; ++mask) {
        at(smr(6)) = 0x80000000 | (mask << 16) | (mask ^ kSid);
        const Selection r = probe(-4);
        assert(r.slot == 6 && r.bank == 2 && !r.asid && r.smr == at(smr(6)) && r.s2cr == 2);
        assert(!touched(smr(7)) && !touched(cb(0)));
        if (mask != 0x7fff) {
            at(smr(6)) ^= (mask + 1) & ~mask; // flip one unmasked bit
            assert(probe(2).slot == 0);
        }
    }
    at(smr(6)) = 0x80000040;
    for (unsigned type = 1; type <= 3; ++type) {
        at(s2cr(6)) = (type << 16) | 5;
        Selection r = probe(-4);
        assert(r.slot == 6 && !r.bank && r.s2cr == at(s2cr(6)));
    }
    reset();
    for (unsigned i = 0; i < 8; ++i) at(smr(i)) = 0x40;
    at(smr(3)) = 0;
    at(s2cr(3)) = 1;
    probe(-5);
    assert(reads == 13 && !touched(cb(1)));
}

static void banks() {
    reset();
    at(0x24) = 0x00010003; // only bank 1 is eligible
    const unsigned dirty[]{cbar(1), cba2r(1), cb(1), cb(1) + 0x58, cb(1) + 0x8f0, cb(1) + 0x7f4};
    for (unsigned off : dirty) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            at(off) = 1u << bit;
            probe(-6);
            assert(!touched(cb(2)) && !touched(cb(1) + 0x24));
        }
        at(off) = 0;
    }
    at(smr(7)) = 0x80000060;
    at(s2cr(7)) = 1;
    probe(-6);
    assert(!touched(cb(1)) && !touched(cbar(1)));
    at(s2cr(7)) = 0x10001; // bypass is not a reference to bank 1
    assert(probe(2).bank == 1 && !touched(cb(0)));
}

static void contexts() {
    reset();
    at(0x20) &= ~(3u << 24); // AArch32 short descriptors possible
    at(smr(0)) = 0x40; // residual invalid SMR
    at(s2cr(1)) = 0x10000; // residual route
    at(smr(2)) = 0x80000060;
    at(s2cr(2)) = 1; // UFS bank, even if currently disabled
    at(s2cr(3)) = 0x20000;
    at(smr(7)) = 0x80001c00;
    at(s2cr(7)) = 0;
    at(cbar(2)) = 0x1f300;
    at(cb(3)) = 1; // enabled context without a route
    at(cba2r(4)) = 1;
    at(cb(7)) = 1; // reserved last bank
    at(cba2r(0)) = 1;
    at(cb(0) + 0x24) = 0x1010000; // low 8-bit ASID alias
    at(cb(0) + 0x2c) = 2u << 16;
    at(cb(1) + 0x30) = 1u << 31;
    at(cb(1) + 0x2c) = 3u << 16;
    at(cb(3) + 0x34) = 0xf0000004;
    at(cb(7) + 0x24) = 5u << 16;
    at(cb(6) + 0x24) = 6u << 16; // disabled, unrouted
    const Selection r = probe(2);
    assert(r.slot == 3 && r.s2cr == 0x20000 && r.bank == 5 && r.asid == 6);
    assert(!touched(s2cr(0)) && !touched(s2cr(4)) && !touched(cb(1)) && !touched(cb(6) + 0x24));
    assert(!touched(cb(0) + 0x30) && !touched(cb(1) + 0x34) && touched(cb(3) + 0x34));
    const unsigned count = reads;
    for (unsigned fail = 1; fail <= count; ++fail) probe(-2, fail);
}

static void exhaustion() {
    reset();
    at(0x20) = 0x48001e80;
    at(0x24) = 0x50000080;
    unsigned id = 1;
    for (unsigned i = 0; i < 128; ++i) {
        if (i == 126) continue;
        at(cb(i)) = 1;
        at(cb(i) + 0x24) = id++ << 16;
        at(cb(i) + 0x2c) = id++ << 16;
    }
    assert(id == 255);
    Selection r = probe(2);
    assert(r.bank == 126 && r.asid == 255 && touched(smr(127)));
    // Synthetic conflicting context formats must fail closed.
    at(cb(127) + 0x34) = id;
    probe(-7);
    at(0x20) |= 1u << 24; // no short descriptors
    assert(probe(2).asid == 255 && !touched(cb(127) + 0x34));
}

int main() {
    geometry();
    wireCapture();
    aliases();
    banks();
    contexts();
    exhaustion();
}
