// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxWifiSelect.h"
#include <assert.h>
#include <string.h>

using nx_wifi::Selection;
using nx_wifi::selectStream;
using nx_wifi::exclusive;

namespace {
uint32_t regs[0xd0000 / 4];
constexpr unsigned smr(unsigned n) { return 0x800 + 4*n; }
constexpr unsigned route(unsigned n) { return 0xc00 + 4*n; }
constexpr unsigned attr(unsigned n) { return 0x1000 + 4*n; }
constexpr unsigned ext(unsigned n) { return 0x1800 + 4*n; }
constexpr unsigned cb(unsigned n) { return 0x80000 + 4096*n; }
uint32_t &word(unsigned offset) {
    assert(!(offset & 3) && offset < sizeof regs);
    return regs[offset / 4];
}
bool readReg(uint32_t off, uint32_t &value) {
    if (off >= cb(0)) {
        const auto field = off & 4095;
        // In particular, forbid CB translation requests, PAR and ATSR.
        assert(off < cb(70) && (!field || field == 0x20 || field == 0x24 ||
               field == 0x28 || field == 0x2c || field == 0x34 || field == 0x58 || field == 0x7f4));
    } else {
        assert(!off || off == 0x20 || off == 0x24 || off == 0x28 ||
               (off >= smr(0) && off < smr(105)) || (off >= route(0) && off < route(105)) ||
               (off >= attr(0) && off < attr(70)) || (off >= ext(0) && off < ext(70)));
    }
    value = word(off);
    return true;
}
void reset() {
    memset(regs, 0, sizeof regs);
    word(0) = 0x2c0406;
    word(0x20) = 0x4c017e69;
    word(0x24) = 0x60000046;
    word(0x28) = 0x5111;
    // Synthetic bypass state, with both UFS banks and QUP reserved.
    word(smr(2)) = 0x80000060;
    word(route(2)) = 68;
    word(attr(2)) = word(attr(68)) = word(attr(69)) = 0x10000;
    word(ext(2)) = word(ext(68)) = word(ext(69)) = 1;
}
void reject(int state) {
    const auto s = selectStream(readReg);
    assert(s.state == state && !s.slot && !s.bank && !s.asid && !s.vmid);
}
void geometryAndRoutes() {
    const unsigned header[] = {0, 0x20, 0x24, 0x28};
    reset();
    for (auto off : header) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            if (!off && bit >= 16 && bit < 20) continue;
            word(off) ^= 1u << bit;
            reject(-3);
            word(off) ^= 1u << bit;
        }
    }
    for (unsigned attr = 0; attr < 16; ++attr) {
        word(0) = 0x200406 | (attr << 16);
        nx_wifi::Report report{};
        const auto selected = selectStream(readReg, &report);
        assert(selected.state == 2 && selected.control == word(0));
        assert(report.control == word(0) && report.id0 == word(0x20) &&
               report.id1 == word(0x24) && report.id2 == word(0x28));
        word(0) |= 1u << 20; // MTCFG enabled, MemAttr would be effective
        reject(-3);
    }
    reset();
    for (unsigned change = 2; change <= 4; ++change) {
        unsigned n = 0;
        const auto unstable = selectStream([&](uint32_t off, uint32_t &val) {
            if (!off && ++n == change) word(0) ^= 1u << 16;
            return readReg(off, val);
        });
        assert(unstable.state == -10);
    }
    reset();
    for (unsigned mask = 0; mask < 0x8000; ++mask) {
        word(smr(104)) = 0x80000000u | (mask << 16) | (mask ^ 0x1401u);
        reject(-4);
    }
    word(smr(104)) = 0x80001401;
    word(route(104)) = 0x20000;
    reject(-4);
    word(smr(104)) = 0x80001400;
    assert(selectStream(readReg).state == 2);
    word(route(104)) = 70;
    reject(-8);
    word(route(104)) = 3u << 16;
    reject(-8);
    for (unsigned i = 0; i < 105; ++i) word(smr(i)) = 4;
    reject(-5);
    word(smr(1)) = 0;
    word(route(1)) = 0x20000;
    assert(selectStream(readReg).slot == 1);
}
void contexts() {
    reset();
    word(route(0)) = 1; // staged for another client
    word(smr(1)) = 0x80001c00;
    word(route(1)) = 3;
    word(cb(4) + 0x58) = 1;
    word(cb(5) + 0x7f4) = 1;
    word(cb(6) + 0x20) = 0x1000;
    word(cb(7) + 0x28) = 0x1000;
    word(cb(8)) = 1;
    reject(-8); // cannot interpret the active bank as ordinary S1
    word(attr(8)) = 0x1f701;
    reject(-8); // HYPC
    word(attr(8)) = 0x1f301;
    word(ext(8)) = 2;
    reject(-8);
    word(ext(8)) = 1;
    word(cb(8) + 0x24) = 0x1010000; // low-byte alias
    word(cb(8) + 0x2c) = 2u << 16;
    word(cb(3) + 0x34) = 3; // short descriptors
    word(attr(69)) |= 2;
    word(cb(2) + 0x24) = 4u << 16;
    word(attr(0)) = 0x1f303;
    const Selection s = selectStream(readReg);
    assert(s.state == 2 && s.slot == 3 && s.bank == 9 && s.asid == 5 && s.vmid == 4);
    reset();
    for (unsigned i = 1; i < 61; ++i) if (i != 2) word(attr(i)) = 0x10000;
    word(attr(2)) = word(ext(2)) = 0;
    reject(-6); // only firmware/UFS/QUP banks left
}
void dormantBanks() {
    reset();
    word(0) = 0x2e0406;
    // Same geometry and skip=4 condition as R2. The actual dormant
    // SCTLR and FSR were not captured in R2, exercise synthetic values.
    for (unsigned i = 1; i < 61; ++i) {
        if (i == 2) continue;
        word(cb(i)) = 0xc01006;
        word(cb(i) + 0x58) = (i % 4) << 9;
    }
    nx_wifi::Report r{};
    const auto s = selectStream(readReg, &r);
    assert(s.state == 2 && s.bank == 1 && s.initialCtl == 0xc01006);
    assert(r.initialCtl == s.initialCtl && !r.skip && r.fsr == 0x200);
    unsigned n = 0;
    const auto drift = selectStream([&](uint32_t off, uint32_t &v) {
        if (off == cb(1) && ++n == 2) word(off) ^= 0x1000;
        return readReg(off, v);
    });
    assert(drift.state == -10);
    word(route(0)) = 1; // staged
    word(smr(1)) = 0x80001c00;
    word(route(1)) = 3; // live bypass
    word(cb(4)) |= 0x20;
    word(cb(5)) |= 0x40;
    word(cb(6) + 0x20) = 4096;
    word(cb(7) + 0x7f4) = 1;
    assert(selectStream(readReg).bank == 8);
    for (unsigned bit = 0; bit < 32; ++bit) {
        if (bit == 9 || bit == 10) continue;
        word(cb(8) + 0x58) = 0x400 | (1u << bit);
        assert(selectStream(readReg).bank == 9);
    }
    for (unsigned i = 8; i < 61; ++i) word(cb(i) + 0x58) = 0x40000400;
    reject(-6);
}
void program(const Selection &s, unsigned phase) {
    word(cb(s.bank)) = 0xc01027;
    word(attr(s.bank)) = 0x1f300 | s.vmid;
    word(ext(s.bank)) = 1;
    word(cb(s.bank) + 0x24) = (s.asid << 16) | 1;
    if (phase) word(route(s.slot)) = s.bank;
    if (phase == 2) word(smr(s.slot)) = 0x80001401;
}
void publication() {
    for (unsigned phase = 0; phase <= 2; ++phase) {
        reset();
        const auto s = selectStream(readReg);
        assert(s.state == 2 && s.asid && s.vmid);
        assert(!exclusive(readReg, s, phase));
        program(s, phase);
        for (unsigned i = 0; i <= 3; ++i) assert(exclusive(readReg, s, i) == (i == phase));
        word(0) ^= 1u << 16;
        assert(!exclusive(readReg, s, phase));
        word(0) ^= 1u << 16;
        const unsigned conflicts[][2] = {
            {smr(104), 0x80011400}, {route(104), s.bank}, {cb(69) + 0x24, s.asid << 16},
            {cb(68) + 0x2c, s.asid << 16}, {attr(2), 0x1f300 | s.vmid},
            {cb(0), 1}, {attr(s.bank), 0x1f300}, {ext(s.bank), 0}, {cb(s.bank), 0},
            {cb(s.bank) + 0x24, 0}, {cb(s.bank) + 0x2c, 0x10000},
            {route(s.slot), 67}, {smr(s.slot), 0x80001400}, {0x24, 0x60000047}
        };
        for (const auto &pair : conflicts) {
            const uint32_t old = word(pair[0]);
            word(pair[0]) = pair[1];
            assert(!exclusive(readReg, s, phase));
            word(pair[0]) = old;
        }
        assert(exclusive(readReg, s, phase));
        assert(word(smr(2)) == 0x80000060 && word(route(2)) == 68);
    }
}
void faults() {
    reset();
    unsigned count = 0;
    auto observe = [&](uint32_t off, uint32_t &val) { ++count; return readReg(off, val); };
    const auto s = selectStream(observe);
    assert(s.state == 2 && count > 2 * (105 + 70));
    for (unsigned i = 1; i <= count; ++i) {
        unsigned n = 0;
        const auto failed = selectStream([&](uint32_t off, uint32_t &val) {
            if (++n != i) return readReg(off, val);
            return i % 2 != 0; // also reject success without a sample
        });
        assert(failed.state == -2 && n == i);
    }
    unsigned n = 0;
    const auto changed = selectStream([&](uint32_t off, uint32_t &val) {
        if (off == smr(s.slot) && ++n == 2) word(off) = 0x80000040;
        return readReg(off, val);
    });
    assert(changed.state == -10);
    reset();
    program(s, 2);
    count = 0;
    assert(exclusive(observe, s, 2));
    for (unsigned i = 1; i <= count; ++i) {
        unsigned reads = 0;
        assert(!exclusive([&](uint32_t off, uint32_t &val) {
            if (++reads != i) return readReg(off, val);
            val = UINT32_MAX;
            return true;
        }, s, 2));
        assert(reads == i);
    }
    const Selection bad[] = {
        {2,0,1,1,0}, {2,0,1,0,1}, {2,0,1,1,256}, {2,0,1,256,1}, {2,105,1,1,1},
        {2,2,1,1,1}, {2,0,0,1,1}, {2,0,2,1,1}, {2,0,61,1,1}, {-1,0,1,1,1},
    };
    count = 0;
    for (const auto &b : bad) assert(!exclusive(observe, b, 2));
    assert(!count);
}
} // namespace

int main() {
    geometryAndRoutes();
    contexts();
    dormantBanks();
    publication();
    faults();
}
