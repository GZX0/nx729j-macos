// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbDma.h"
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

static void reject(Owner o, Status why, Window w = window, Function f = console) {
    for (uint64_t &x : pool) x = sentinel;
    Config c{};
    c.sid = 0x40;
    c.ttbr0 = rootPa;
    assert(build(o, w, f, c) == why);
    assert(!c.sid && !c.ttbr0 && !c.bytes && !c.iova && !c.generation);
    for (uint64_t x : pool) assert(x == sentinel);
    if (why == Status::BadWindow) assert(!o.snapshots);
    if (why == Status::BadWindow || why == Status::NoGrant || why == Status::Endpoints ||
        why == Status::NotHalted || why == Status::Unsupported) assert(!o.reads);
}

static void gates() {
    for (unsigned fail = 1; fail <= 2; ++fail) {
        Owner o{};
        o.bad = fail;
        o.defect = 1;
        reject(o, fail == 1 ? Status::NoGrant : Status::Changed);
    }
    for (unsigned n = 0; n < 22; ++n) {
        Owner o{};
        Grant &g = o.grant;
        switch (n) {
            case 0: g.exclusive = false; break;
            case 1: g.coherent = false; break;
            case 2: g.lockHeld = false; break;
            case 3: g.sid = 0x60; break; // UFS
            case 4: g.asid = 0; break;
            case 5: g.asid = 256; break;
            case 6: g.generation = 0; break;
            case 7: g.usb.state = nx_usb::Active; break;
            case 8: g.usb.dev = 1u << 31; break;
            case 9: g.usb.dev = 1u << 30; break;
            case 10: g.usb.status = 0; break;
            case 11: g.usb.status = UINT32_MAX; break;
            case 12: g.usb.ctl = 0x1000; break;
            case 13: g.usb.ctl |= 0x800; break;
            case 14: g.usb.hw = 1; break;
            case 15: g.usb.off |= 1; break;
            case 16: g.usb.pipe = 3; break;
            case 17: g.usb.reset = 1; break;
            case 18: g.usb.ref = 2; break;
            case 19: g.usb.id = 0; break;
            case 20: g.idr2 &= ~0x1000u; break; // 4K pages not supported
            case 21: g.idr2 = 0x1061; break;   // reserved output width
        }
        reject(o, n < 7 ? Status::NoGrant : n < 20 ? Status::NotHalted : Status::Unsupported);
        Owner stable{};
        stable.second = &g;
        reject(stable, Status::Changed);
    }
    Grant next = Owner{}.grant;
    Owner o{};
    o.second = &next;
    ++next.generation;
    reject(o, Status::Changed);
    --next.generation;
    next.usb.cap = cap(7, 8);
    reject(o, Status::Changed);
}

static void endpoints() {
    for (unsigned n = 0; n <= 4; ++n) {
        for (unsigned net = 0; net < 2; ++net) {
            const Function f{n, net != 0};
            const unsigned required = net ? 9 : 1 + 2 * n;
            Owner o{};
            o.grant.usb.cap = cap(required, required);
            if (!n || n > 3) {
                reject(o, Status::Endpoints, window, f);
                continue;
            }
            Config c{};
            assert(build(o, window, f, c) == Status::Ok);
            for (unsigned side = 0; side < 2; ++side) {
                const unsigned cases[] = {0, required - 1, 17};
                for (unsigned shortfall : cases) {
                    Owner bad{};
                    bad.grant.usb.cap = side ? cap(required, shortfall) : cap(shortfall, required);
                    reject(bad, Status::Endpoints, window, f);
                }
            }
        }
    }
    Owner o{};
    o.grant.usb.cap = (8u << 18) | (7u << 12); // impossible total < IN
    reject(o, Status::Endpoints);
}

static void allocations() {
    const size_t lengths[] = {0, window.bytes - 1, window.bytes + 1};
    for (size_t n : lengths) {
        Window w = window;
        w.bytes = n;
        reject({}, Status::BadWindow, w);
    }
    Window w = window;
    w.tableBytes -= 4096;
    reject({}, Status::BadWindow, w);
    w = window;
    w.data = nullptr;
    reject({}, Status::BadWindow, w);
    w.data = data + 4096;
    reject({}, Status::BadWindow, w);
    w = window;
    ++w.tables;
    reject({}, Status::BadWindow, w);
    w.tables = reinterpret_cast<uint64_t *>(data + 0x1c000);
    reject({}, Status::BadWindow, w);
    for (unsigned i = 1; i <= 36; ++i) {
        for (unsigned d = 2; d <= 6; ++d) {
            Owner o{};
            o.bad = i;
            o.defect = d;
            reject(o, d == 6 && i != 1 && i != 33 ? Status::Discontiguous : Status::BadPage);
        }
    }
    for (unsigned t = 0; t <= 1; ++t) {
        Owner o{};
        uint64_t &base = t ? o.tableBase : o.dataBase;
        base = 0x90000000;
        reject(o, Status::Alias); // no identity or table IOVA alias
        base = 0x9001c000;
        reject(o, Status::Alias);
        base = 0x15000000;
        reject(o, Status::BadPage);
        base = UINT64_MAX - 0x3fff;
        reject(o, Status::BadPage);
        base = (UINT64_C(1) << 36) - (t ? 0 : 0x4000);
        reject(o, Status::BadPage);
        base = (UINT64_C(1) << 36) - (t ? 0x4000 : 0x20000);
        Config c{};
        assert(build(o, window, console, c) == Status::Ok);
    }
    Owner o{};
    o.tableBase = dataPa + 0x1c000;
    reject(o, Status::Alias);
    o.tableBase = dataPa + 0x20000;
    Config c{};
    assert(build(o, window, console, c) == Status::Ok);
}

static void mapping() {
    Owner o{};
    Config c{};
    assert(build(o, window, console, c) == Status::Ok);
    assert(o.reads == 36 && o.snapshots == 2 && c.ttbr0 == (rootPa | UINT64_C(9) << 48));
    assert(c.sid == 0x40 && c.iova == 0x90000000 && c.bytes == 0x20000);
    assert(c.mair == 0xff44 && c.tcr == 0x803020 && c.tcr2 == 0x38001);
    assert(c.cbar == 0x1f300 && c.cba2r == 1 && c.sctlr == 0xc01027);
    assert(audit(o, window, console, c) == Status::Ok);

    // Independently walk all 2^20 page addresses of the 32-bit TTBR0.
    // No blocks, spare table entries, extra aliases or executable pages.
    unsigned mapped = 0;
    for (uint64_t va = 0; va < (UINT64_C(1) << 32); va += 4096) {
        uint64_t entry = 0;
        for (unsigned level = 0; level < 3; ++level) {
            const unsigned slot = (va >> (30 - 9 * level)) & 511;
            entry = tables[512 * level + slot];
            if (!entry) break;
            if (level < 2) assert(entry == (rootPa + 4096 * (level + 1) + 3));
        }
        if (va < 0x90000000 || va >= 0x90020000) assert(entry == 0);
        else {
            assert(entry == ((dataPa + va - 0x90000000) | UINT64_C(0x0060000000000f47)));
            ++mapped;
        }
    }
    assert(mapped == 32);
    for (unsigned i = 0; i < 2048; ++i) {
        if (i != 2 && i != 512 + 128 && !(i >= 1024 && i < 1056)) assert(!tables[i]);
        tables[i] ^= 1;
        assert(audit(o, window, console, c) == Status::BadTable);
        tables[i] ^= 1;
    }
    Config changed = c;
    changed.sctlr &= ~1u;
    assert(audit(o, window, console, changed) == Status::BadConfig);
    changed = c;
    changed.ttbr0 += 0x4000;
    assert(audit(o, window, console, changed) == Status::BadConfig);
    ++o.grant.generation;
    assert(audit(o, window, console, c) == Status::BadConfig);
    o.grant.exclusive = false;
    assert(audit(o, window, console, c) == Status::NoGrant);
}

int main() {
    for (uint8_t &x : backing) x = 0x5a;
    gates();
    endpoints();
    allocations();
    mapping();
    for (uint8_t x : backing) assert(x == 0x5a);
}
