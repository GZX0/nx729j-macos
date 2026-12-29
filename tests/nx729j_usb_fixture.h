// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NxUsbStream.h"
#include <assert.h>

using namespace nx_usb::dma;
constexpr uint64_t dataPa = UINT64_C(0x880000000), rootPa = UINT64_C(0x890000000);
constexpr uint64_t sentinel = UINT64_C(0xace01234bad00000);
// Windows COFF limits alignas to 8192. Align within the backing arrays.
template<class T>
static T *aligned(T *base) {
    return base + ((-reinterpret_cast<uintptr_t>(base)) & 0x3fff) / sizeof(T);
}
static uint8_t backing[0x24000];
static uint64_t pool[4096];
static uint8_t *const data = aligned(backing);
static uint64_t *const tables = aligned(pool);
static const Window window{data, 0x20000, tables, 0x4000};
static constexpr Function console{1, false};

constexpr uint32_t cap(unsigned in, unsigned out) {
    return ((in + out) << 12) | (in << 18) | 5;
}
struct Owner {
    Grant grant{{nx_usb::Halted, 0xa00, 0, 7, 3, 0x33310000, 0x2000, 0x408002,
                 0, 0x400000, cap(8, 8)}, 1, 0x40, 9, 0x1011, true, true, true};
    uint64_t dataBase = dataPa, tableBase = rootPa;
    unsigned reads = 0, snapshots = 0, bad = 0, defect = 0;
    Grant *second = nullptr;
    bool snapshot(Grant &g) {
        if (++snapshots == bad && defect == 1) return false;
        g = second && snapshots == 2 ? *second : grant;
        return true;
    }
    bool page(const void *ptr, Page &p) {
        const unsigned pos = reads++ % 36;
        const auto va = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t first = reinterpret_cast<uintptr_t>(pos < 32 ? window.data :
                                                            reinterpret_cast<uint8_t *>(window.tables));
        const unsigned offset = (pos % 32) * 4096;
        assert(va == first + offset);
        p = {(pos < 32 ? dataBase : tableBase) + offset, true, true, true};
        if (reads == bad) {
            if (defect == 2) return false;
            if (defect == 3) p.pinned = false;
            if (defect == 4) p.dedicated = false;
            if (defect == 5) p.wbInnerShareable = false;
            if (defect == 6) p.pa += 4096;
        }
        return true;
    }
};

struct WireIo : Owner {
    static constexpr unsigned cb = 130 * 4096;
    uint32_t global[0x2000 / 4]{}, context[4096 / 4]{};
    unsigned loads = 0, writes = 0, ticks = 0, failRead = 0, failWrite = 0;
    unsigned corruptAt = 0, corruptReg = 0, corruptIndex = 2048;
    bool cleaned = false, timeout = false, lease = true;
    WireIo() {
        grant.idr2 = 0x5111;
        at(0) = 0x2c0406;
        at(0x20) = 0x4c017e69;
        at(0x24) = 0x60000046;
        at(0x28) = grant.idr2;
        at(0x800) = 0x80000060;
        at(0xc00) = 68;
        at(0xc04) = 2u << 16; // clean FAULT route
    }
    uint32_t &at(unsigned off) {
        assert(!(off & 3));
        if (off < sizeof global) return global[off / 4];
        assert(off >= cb && off < cb + sizeof context);
        const unsigned local = off - cb;
        assert(local != 0x50 && local != 0x54 && local < 0x800);
        return context[local / 4];
    }
    bool locked(uint64_t g, Reservation r) {
        return lease && g == grant.generation && r.slot == 1 && r.bank == 2;
    }
    bool cleanToPoC(void *p, unsigned bytes) {
        assert(!cleaned && !writes && p == tables && bytes == 0x4000);
        cleaned = true;
        return true;
    }
    bool load32(uint32_t off, uint32_t &v) {
        v = at(off);
        if (off == cb + 0x7f4 && writes == 12 && (timeout || ticks < 2)) v = 1;
        return ++loads != failRead;
    }
    bool store32(uint32_t off, uint32_t v) {
        const unsigned order[]{0x1808, 0x1008, cb + 0x10, cb + 0x30, cb + 0x20,
                               cb + 0x24, cb + 0x28, cb + 0x2c, cb + 0x38, cb + 0x3c,
                               cb + 0x618, cb + 0x7f0, cb, 0xc04, 0x804};
        assert(cleaned && writes < 15 && off == order[writes]);
        if (off == cb + 0x618 || off == cb + 0x7f0) assert(v == 0);
        if (off == cb) assert(ticks == 2 && v == 0xc01027);
        if (off == 0xc04) assert(!at(0x804) && v == 2);
        if (off == 0x804) assert(at(0xc04) == 2 && v == 0x80000040);
        at(off) = v;
        if (++writes == corruptAt) {
            if (corruptIndex < 2048) tables[corruptIndex] ^= 1;
            else if (corruptReg == 0x808) at(corruptReg) = 0x803f0041; // masked alias
            else if (corruptReg == UINT32_MAX) lease = false;
            else at(corruptReg) ^= 2;
        }
        return writes != failWrite;
    }
    bool store64(uint32_t, uint64_t) { assert(false); return false; }
    bool load64(uint32_t, uint64_t &) { assert(false); return false; }
    void delayUs(unsigned us) { assert(us == 1 && ++ticks <= 1000); }
};
