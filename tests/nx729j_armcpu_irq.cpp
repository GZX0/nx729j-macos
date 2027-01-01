// SPDX-License-Identifier: BSD-2-Clause-Patent
// No real MMIO. Assert every distributor store including its single-bit scope.
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct IOLock { bool held; };
struct ArmCpuSpi { uint32_t id; void (*handler)(void *); void *context; volatile uint64_t count; uint64_t targetAffinity; };
static int32_t gSpiCpuArg = -1;
static volatile uint32_t gSmpSpiReady = 1;
constexpr unsigned ARMCPU_SMP_SLOTS = 16, ARMCPU_SPI_SLOTS = 24;
static unsigned kIpiSpiBase = 1004;
static IOLock lock;
static IOLock *gSpiRegistrationLock = &lock;
static ArmCpuSpi gSpi[ARMCPU_SPI_SLOTS];
static uint32_t gSpiRoutes[1024], gBootLogicalId = 0;
static volatile uint32_t gSpiUsed, gBootRegistered = 1, gGicShared = 1, armcpu_gic_ready = 1, gCoreOnlineMask = 1;
static volatile uint32_t gSleepDeepPending, gSpiSleepPendingRestore, gSpiParkedToBoot, sleeping;
static volatile uint32_t *sleepFlag = &sleeping;
#define sheng_system_sleeping (*sleepFlag)
static bool quiescing, gSpiIpi = true;
static bool ml_is_quiescing() { return quiescing; }
static uint64_t gBootAffinity = 0x8000010203ULL;
static uintptr_t gDist = 0x17100000;
static void IOLockLock(IOLock *p) { assert(p == &lock && !lock.held); lock.held = true; }
static void IOLockUnlock(IOLock *p) { assert(p == &lock && lock.held); lock.held = false; }

struct Line { unsigned id, word, bit, cfg, edge, router; };
constexpr Line lines[] = {
    {37,  0x04, 0x20, 0xc08, 0x0800, 0x6128}, // RSC
    {261, 0x20, 0x20, 0xc40, 0x0800, 0x6828}, // IPCC
    {518, 0x40, 0x40, 0xc80, 0x2000, 0x7030}, // PDC6
};
static Line line;
static unsigned reads, routes, flips, changeAt;
static uint32_t control, typer, registers[0x1000 / 4];
static uint64_t router;
static uint8_t priority;
static bool checkPeers;
static uint64_t peerRouter[3];
static uint8_t peerPriority[3];
static void (*serviceStore)(unsigned);
static unsigned stores, lose, newPending, quiesceAt;
static unsigned irqStore, groupRead, changedGroupRead;
static unsigned delayedDisable, delayedEoi, delayedLevel, dispatchAt;
static uint32_t read32(uintptr_t base, unsigned off) {
    assert(lock.held && base == 0x17100000);
    ++reads;
    if (!off && delayedDisable) { --delayedDisable; return control | (1U << 31); }
    if (off == 0x300 + line.word && delayedEoi) { --delayedEoi; return line.bit; }
    if (off == 0x200 + line.word && delayedLevel) { --delayedLevel; return line.bit; }
    const bool flip = off == changeAt && ++flips == 2;
    if (!off) return control ^ (flip ? 1U << 31 : 0);
    if (off == 4) return typer ^ (flip ? 1U : 0);
    if (checkPeers) for (const auto &p : lines) {
        if (p.id == line.id) continue;
        if (off == 0x80 + p.word || off == 0x100 + p.word || off == 0x200 + p.word ||
            off == 0x300 + p.word || off == p.cfg) return registers[off / 4];
    }
    if (off == 0xc0 && ++groupRead == changedGroupRead) return registers[off / 4] ^ 1U;
    assert(off == 0x80 + line.word || off == 0x100 + line.word || off == 0x200 + line.word ||
           off == 0x300 + line.word || off == line.cfg);
    return registers[off / 4] ^ (flip ? (off == line.cfg ? line.edge : line.bit) : 0);
}
static uint64_t read64(uintptr_t base, unsigned off) {
    if (checkPeers) for (unsigned i = 0; i < 3; ++i) if (off != line.router && off == lines[i].router) {
        assert(lock.held && base == 0x17100000);
        return peerRouter[i];
    }
    assert(lock.held && base == 0x17100000 && off == line.router);
    ++routes;
    if (routes == 2 && changeAt == 0xff00) sleeping = 1;
    return router ^ ((routes == 2 && changeAt == off) ? 1ULL : 0ULL);
}

static bool store() {
    assert(lock.held);
    ++stores;
    if (stores == dispatchAt) ++gSpi[1].count;
    if (stores == newPending) registers[(0x200 + line.word) / 4] |= line.bit;
    if (stores == quiesceAt) quiescing = true;
    return stores != lose;
}
static uint8_t read8(uintptr_t base, unsigned off) {
    if (checkPeers) for (unsigned i = 0; i < 3; ++i) if (line.id != lines[i].id && off == 0x400 + lines[i].id) {
        assert(lock.held && base == 0x17100000);
        return peerPriority[i];
    }
    assert(lock.held && base == 0x17100000 && off == 0x400 + line.id);
    return priority;
}
static void write8(uintptr_t base, unsigned off, uint8_t value) {
    assert(base == 0x17100000 && off == 0x400 + line.id && value == 0xa0);
    if (store()) priority = value;
}
static void write64(uintptr_t base, unsigned off, uint64_t value) {
    assert(base == 0x17100000 && off == line.router && value == gBootAffinity);
    if (store()) router = value;
}
static void write32(uintptr_t base, unsigned off, uint32_t value) {
    assert(base == 0x17100000);
    if (irqStore) {
        assert(!lock.held && off == irqStore && value == line.bit);
        irqStore = 0;
        return;
    }
    if (serviceStore) {
        assert(lock.held && line.id == 261 && value == 0x20 && stores < 3);
        assert(off == (stores == 1 ? 0x120u : 0x1a0u));
    } else if (off == line.cfg) {
        assert((value ^ registers[off / 4]) == line.edge);
        assert(bool(value & line.edge) == (line.id == 518));
        if (store()) registers[off / 4] = value;
        return;
    }
    assert(value == line.bit && (off == 0x100 + line.word || off == 0x180 + line.word));
    if (!serviceStore) assert(gSpiRoutes[line.id] && gSpiUsed == 2 && gSpi[1].id == line.id && gSpi[1].handler);
    auto &enabled = registers[(0x100 + line.word) / 4];
    if (store()) enabled = off == 0x100 + line.word ? enabled | line.bit : enabled & ~line.bit;
    if (serviceStore) serviceStore(stores);
}

#include "Reader.inc"
#ifdef NX_GENERIC_SPI_TEST
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnNotReady, kIOReturnBadArgument, kIOReturnExclusiveAccess,
       kIOReturnNoResources, kIOReturnTimeout, kIOReturnNotFound };
static IOLock *spiRegistrationLock() { return gSpiRegistrationLock; }
static unsigned gSpiRrCursor, armcpu_spi_retargeted;
static uint64_t spiSelectAffinity(unsigned, uint32_t *) { abort(); }
static bool waitClear(uintptr_t, unsigned, unsigned) { abort(); }
#include "Generic.inc"
#endif

static void arrange(unsigned value = 0) {
    stores = lose = newPending = quiesceAt = 0;
    delayedDisable = delayedEoi = delayedLevel = dispatchAt = gNxRscExpected = 0;
    irqStore = groupRead = changedGroupRead = 0;
    priority = 0;
    quiescing = false;
    reads = routes = flips = 0;
    changeAt = UINT32_MAX;
    control = 0x12;
    typer = 31;
    memset(gSpiRoutes, 0, sizeof gSpiRoutes);
    memset(gSpi, 0, sizeof gSpi);
    memset(gNxAdspOwners, 0, sizeof gNxAdspOwners);
    gSpiUsed = (value & 1U) ? 2 : 1;
    gSpi[0].id = 240;
    if (value & 1U) {
        gSpi[1].id = line.id;
        gSpiRoutes[line.id] = 2;
    }
    // Neighbouring lines have the opposite state, including shared word bits.
    auto set = [&](unsigned off, unsigned mask, unsigned flag) {
        registers[off / 4] = value & flag ? mask : ~mask;
    };
    set(0x80 + line.word, line.bit, 32);
    set(0x100 + line.word, line.bit, 2);
    set(0x200 + line.word, line.bit, 4);
    set(0x300 + line.word, line.bit, 8);
    set(line.cfg, line.edge, 16);
    router = (value & 64) ? gBootAffinity : gBootAffinity ^ 0x200ULL;
}

static void check(unsigned expected) {
    uint32_t flags = ~0U;
    uint64_t route = ~0ULL;
    assert(!armcpu_nx_adsp_irq(line.id, &flags, &route));
    assert(!lock.held && flags == expected && route == router && routes == 2);
}

static void reject(unsigned id) {
    uint32_t flags = ~0U;
    uint64_t route = ~0ULL;
    assert(armcpu_nx_adsp_irq(id, &flags, &route) < 0);
    assert(!lock.held && !flags && !route);
}

static void handler(void *) { assert(false); }
static void wrong(void *) { assert(false); }
#ifdef NX_GENERIC_SPI_TEST
static void exclusive(unsigned id) {
    const unsigned n = stores, used = gSpiUsed, mask = gSpiRoutes[id], before = reads;
    assert(armcpu_spi_attach(id, false, wrong, nullptr, nullptr, nullptr) == kIOReturnExclusiveAccess);
    assert(armcpu_spi_share(id, wrong, nullptr) == kIOReturnExclusiveAccess);
    assert(armcpu_spi_share(id, handler, &lock) == kIOReturnExclusiveAccess);
    assert(armcpu_spi_mask(id, false) == (mask ? kIOReturnExclusiveAccess : kIOReturnNotFound));
    if (mask) {
        irqStore = 0x180 + line.word;
        assert(!armcpu_spi_mask(id, true) && !irqStore);
    }
    assert(!lock.held && gSpiUsed == used && gSpiRoutes[id] == mask && stores == n && reads == before);
}
static void sharing() {
    const Line candidates[] = {lines[0], lines[1], lines[2], {493, 0x3c, 0x2000, 0xc78, 0x08000000, 0x6f68}};
    for (const auto &l : candidates) {
        line = l;
        arrange(32);
        // A legacy route won registration first. The NX claim must
        // fail without converting this level interrupt into an exclusive one.
        gSpi[1] = {l.id, handler, nullptr, 0, gBootAffinity};
        gSpiUsed = 2;
        gSpiRoutes[l.id] = 2;
        assert(armcpu_nx_adsp_reserve(l.id, wrong) && !stores);
        assert(!armcpu_spi_share(l.id, wrong, &lock) && gSpiUsed == 3 && gSpiRoutes[l.id] == 6);
        assert(!armcpu_spi_share(l.id, wrong, &lock) && gSpiUsed == 3);
        irqStore = 0x100 + line.word;
        assert(!armcpu_spi_mask(l.id, false) && !irqStore);
        assert(armcpu_spi_attach(l.id, false, handler, nullptr, nullptr, nullptr) == kIOReturnExclusiveAccess);
        assert(!lock.held && !stores);
    }
}
#endif
static void reservations() {
    // Match the real reservation order. Each owner must survive when
    // the next line is acquired. Other routes can still be shared.
    line = lines[1];
    arrange();
    router = gBootAffinity;
    const Line order[] = {lines[1], lines[0], lines[2]};
    for (const auto &l : order) {
        line = l;
        registers[(0x80 + l.word) / 4] = l.bit;
        registers[(0x100 + l.word) / 4] = registers[(0x200 + l.word) / 4] =
            registers[(0x300 + l.word) / 4] = 0;
        registers[l.cfg / 4] = l.id == 518 ? l.edge : 0;
        assert(!armcpu_nx_adsp_reserve(l.id, handler));
    }
    assert(gSpiUsed == 4 && stores == 3);
#ifdef NX_GENERIC_SPI_TEST
    line = {240, 0x1c, 0x10000, 0xc3c, 2, 0x6780};
    registers[line.cfg / 4] = 0;
    gSpiRoutes[240] = 1;
    assert(!armcpu_spi_share(240, wrong, &lock) && gSpiUsed == 5 && gSpiRoutes[240] == 17);
#endif
    for (const auto &l : order) {
        line = l;
        reads = routes = 0;
        check(l.id == 518 ? 0x71 : 0x61);
#ifdef NX_GENERIC_SPI_TEST
        exclusive(l.id);
#endif
    }
    for (const auto &l : lines) {
        line = l;
        const unsigned id = l.id;
        // Start with a different route and trigger to exercise every store.
        const unsigned base = id == 518 ? 32 : 48;
        const unsigned ready = id == 518 ? 0x71 : 0x61;
        uint32_t observed = 0;
        auto reserve = [&] {return armcpu_nx_adsp_reserve(id, handler);};
        auto enable = [&] {return armcpu_nx_adsp_enable(id, handler, &observed);};
        // A matching callback in a generic slot is not an NX reservation.
        arrange(ready);
        gSpi[1] = {id, handler, nullptr, 0, gBootAffinity};
        priority = 0xa0;
        assert(enable() && !observed && !stores);
        gSpi[2].id = id;
        gSpiRoutes[id] = 6;
        ++gSpiUsed;
        reject(id);
        arrange(base);
        assert(armcpu_nx_adsp_reserve(240, handler) && armcpu_nx_adsp_reserve(id, nullptr));
        assert(armcpu_nx_adsp_enable(240, handler, &observed) && enable() && !stores && !lock.held);
        gSmpSpiReady = 0;
        assert(reserve() && !stores);
        gSmpSpiReady = 1;
        for (unsigned value = 0; value < 128; ++value) {
            arrange(value);
            if ((value & 47) != 32) {
                assert(reserve() && !stores && !lock.held);
                continue;
            }
            assert(!reserve() && gSpiUsed == 2 && gSpiRoutes[id] == 2 && gSpi[1].handler == handler);
            assert(priority == 0xa0 && router == gBootAffinity && !lock.held);
#ifdef NX_GENERIC_SPI_TEST
            exclusive(id);
#endif
            reads = routes = 0; check(ready);
            const auto n = stores;
            assert(reserve() && armcpu_nx_adsp_enable(id, wrong, &observed) && !observed);
            assert(armcpu_nx_adsp_enable(id, handler, nullptr) && stores == n);
            assert(!enable() && stores == n + 1 && observed == (id == 518 ? 0xa007u : 0xa003u));
#ifdef NX_GENERIC_SPI_TEST
            exclusive(id);
#endif
            reads = routes = 0; check(ready | 2);
            assert(enable() && !observed && stores == n + 1 && !lock.held);
        }
        for (unsigned at=1; at <= 4; ++at) {
            for (unsigned fault=0; fault < 3; ++fault) {
                arrange(base);
                (fault == 0 ? lose : fault == 1 ? newPending : quiesceAt) = at;
                if (at < 4) {
                    assert(reserve() && gSpiUsed == 1 && !gSpiRoutes[id]);
                    for (const auto &owner : gNxAdspOwners) assert(!owner.route && !owner.handler);
                }
                else assert(!reserve() && enable() && !observed && gSpiUsed == 2 && gSpiRoutes[id] == 2);
#ifdef NX_GENERIC_SPI_TEST
                if (at == 4) exclusive(id);
#endif
                assert(!lock.held && !(registers[(0x100 + l.word) / 4] & l.bit));
                if (fault == 1) assert(registers[(0x200 + l.word) / 4] & l.bit);
            }
        }
        for (unsigned fault=0; fault < 9; ++fault) {
            arrange(base);
            assert(!reserve() && stores == 3);
            if (fault == 0) priority = 0;
            if (fault == 1) ++gSpi[1].count;
            if (fault == 2) gSpi[1].context = &lock;
            if (fault == 3) gSpi[1].targetAffinity ^= 1;
            if (fault == 4) { gSpi[2].id=id; gSpiRoutes[id]=6; ++gSpiUsed; }
            if (fault == 5) registers[(0x200 + l.word) / 4] |= l.bit;
            if (fault == 6) gSpi[1].handler = wrong;
            if (fault == 7) { gSpi[1].id = 240; gSpiRoutes[id] = 0; }
            if (fault == 8) {
                gSpi[2] = {id, handler, nullptr, 0, gBootAffinity};
                gSpi[1].id = 240; gSpiRoutes[id] = 4; ++gSpiUsed;
            }
            if (fault >= 2 && fault != 5) reject(id);
            assert(enable() && !observed && stores == 3 && !lock.held);
#ifdef NX_GENERIC_SPI_TEST
            exclusive(id);
#endif
        }
    }
}
static void rsc_rearm() {
    // Even with the same callback, IPCC and the watchdog cannot authorize SPI5.
    for (const auto &l : lines) {
        line = l;
        arrange(0x60);
        assert(!armcpu_nx_adsp_reserve(l.id, handler));
        const auto n = stores;
        gSpi[1].count = 1;
        assert(armcpu_nx_rsc_rearm(handler, 1) && stores == n && !lock.held);
    }
    line = lines[0];
    auto &enabled = registers[(0x100 + line.word) / 4];
    uint32_t observed = 0;
    auto setup = [&]() {
        arrange(0x60);
        assert(!armcpu_nx_adsp_reserve(37, handler));
        assert(!armcpu_nx_adsp_enable(37, handler, &observed) && observed == 0xa003);
        assert(armcpu_nx_rsc_rearm(handler, 1) && stores == 2 && !lock.held);
        // spiDispatch increments count before calling the masking handler.
        ++gSpi[1].count;
        enabled &= ~line.bit;
        stores = 0;
    };
    setup();
    assert(armcpu_nx_rsc_rearm(nullptr, 1) && armcpu_nx_rsc_rearm(wrong, 1));
    assert(armcpu_nx_rsc_rearm(handler, 0) && armcpu_nx_rsc_rearm(handler, 2));
    assert(armcpu_nx_adsp_enable(37, handler, &observed) && !observed && !stores);
    for (unsigned count = 1; count <= 3; ++count) {
        gSpi[1].count = count;
        delayedDisable = delayedEoi = delayedLevel = 3;
        assert(!armcpu_nx_rsc_rearm(handler, count) && stores == count && !lock.held);
        assert(!delayedDisable && !delayedEoi && !delayedLevel && enabled == UINT32_MAX);
        enabled &= ~line.bit;
        assert(armcpu_nx_rsc_rearm(handler, count) && stores == count && !lock.held);
    }
    for (unsigned fault = 0; fault < 18; ++fault) {
        setup();
        switch (fault) {
        case 0: gSpi[1].count = 0; break;
        case 1: gSpi[1].count = 2; break;
        case 2: gSpi[1].count = (1ULL << 32) | 1; break;
        case 3: gSpi[1].context = &lock; break;
        case 4: gSpi[1].handler = wrong; break;
        case 5: gNxAdspOwners[0].route = 0; break;
        case 6: gSpiRoutes[37] |= 1; break;
        case 7: enabled |= line.bit; break;
        case 8: priority ^= 1; break;
        case 9: router ^= 1; break;
        case 10: registers[line.cfg / 4] |= line.edge; break;
        case 11: delayedDisable = 65; break;
        case 12: delayedEoi = 65; break;
        case 13: delayedLevel = 65; break;
        case 14: lose = 1; break;
        case 15: quiesceAt = 1; break;
        case 16: newPending = 1; break;
        case 17: dispatchAt = 1; break;
        }
        assert(armcpu_nx_rsc_rearm(handler, 1) && !lock.held);
        assert(stores == (fault >= 14 ? 2u : 0u));
        assert(bool(enabled & line.bit) == (fault == 7));
        if (fault == 16) assert(registers[(0x200 + line.word) / 4] & line.bit);
        if (fault == 14) assert(armcpu_nx_rsc_rearm(handler, 1) && stores == 2);
    }
}
// GIC word covering PDC pins 0..31. The callback runs under the
// registration lock and must never be invoked a second time on failure.
struct PdcCall {
    unsigned calls = 0;
    unsigned fault = 0, id = 518;
    int result = 0;
    void disturb() const {
        const unsigned bit = 1U << (id - 512);
        switch (fault) {
        case 0: break;
        case 1: registers[0xc0 / 4] &= ~bit; break;
        case 2: registers[0x140 / 4] |= bit; break;
        case 3: registers[0x240 / 4] |= bit; break;
        case 4: registers[0x340 / 4] |= bit; break;
        case 5: gSpiRoutes[id] |= 1; break;
        case 6: gSpi[0].id = id; break; // missing route bitmap
        case 7: gSpi[1].count = 1; break;
        case 8: gSpi[1].handler = wrong; break;
        case 9: gSpi[1].context = &lock; break;
        case 10: gSpi[1].targetAffinity ^= 1; break;
        case 11: priority = 0x80; break;
        case 12: router ^= 1; break;
        case 13: registers[line.cfg / 4] ^= line.edge; break;
        case 14: gNxAdspOwners[2].route = 0; break;
        case 15: gNxAdspOwners[2].route |= 1; break;
        case 16: gNxAdspOwners[2].handler = wrong; break;
        case 17: gSpiUsed = ARMCPU_SPI_SLOTS + 1; break;
        case 18: kIpiSpiBase = 530; break; // software IPI on a sibling
        case 19: quiescing = true; break;
        case 20: control |= 1U << 31; break;
        case 21: typer = 15; break;
        case 22: gNxAdspOwners[2].route = 1U << 31; break;
        case 23: gNxAdspOwners[1] = {}; break; // generic IPCC slot
        case 24: gNxAdspOwners[1].handler = handler; break;
        case 25: gSpi[2].count = 1; break;
        case 26: peerPriority[1] = 0; break;
        case 27: gSpi[2].context = &lock; break;
        case 28: gSpi[2].targetAffinity ^= 1; break;
        case 29: gSpiRoutes[261] |= 1; break;
        case 30: gNxAdspOwners[1].route = 1U << 31; break;
        case 31: gNxAdspOwners[0] = {1, wrong}; break;
        case 32: gSpi[0].id = 37; gSpiRoutes[37] = 1; break;
        case 33: case 34: peerRouter[fault - 33] ^= 1; break;
        case 35: case 36: case 37: case 38: case 39:
        case 40: case 41: case 42: case 43: case 44: {
            const auto &p = lines[(fault - 35) / 5];
            const unsigned offsets[] = {0x80 + p.word, 0x100 + p.word, 0x200 + p.word,
                                        0x300 + p.word, p.cfg};
            const unsigned field = (fault - 35) % 5;
            registers[offsets[field] / 4] ^= field == 4 ? p.edge : p.bit;
            break;
        }
        default: abort();
        }
    }
    static int invoke(void *ctx) {
        auto &c = *static_cast<PdcCall *>(ctx);
        assert(lock.held && !c.calls++);
        c.disturb();
        return c.result;
    }
};
static void pdc_guard() {
    line = lines[2];
    auto setup = []() {
        checkPeers = false;
        kIpiSpiBase = 1004;
        arrange(0x70);
        registers[0xc0 / 4] = UINT32_MAX;
        registers[0x140 / 4] = registers[0x240 / 4] = registers[0x340 / 4] = 0;
        assert(!armcpu_nx_adsp_reserve(518, handler));
        for (unsigned i = 0; i < 2; ++i) {
            const auto &p = lines[i];
            registers[(0x80 + p.word) / 4] = p.bit;
            registers[(0x100 + p.word) / 4] = registers[(0x200 + p.word) / 4] =
                registers[(0x300 + p.word) / 4] = registers[p.cfg / 4] = 0;
            peerRouter[i] = gBootAffinity;
        }
        line = lines[1];
        assert(!armcpu_nx_adsp_reserve(261, wrong));
        peerPriority[1] = priority;
        line = lines[2];
        checkPeers = true;
        stores = groupRead = 0;
    };
    PdcCall c{};
    auto run = [&]() {
        const int rc = armcpu_nx_pdc_guard(handler, PdcCall::invoke, &c);
        assert(!lock.held && !stores);
        return rc;
    };
    setup();
    assert(armcpu_nx_pdc_guard(nullptr, PdcCall::invoke, &c) == -1);
    assert(armcpu_nx_pdc_guard(handler, nullptr, &c) == -1);
    assert(armcpu_nx_pdc_guard(handler, PdcCall::invoke, nullptr) == -1);
    assert(armcpu_nx_pdc_guard(wrong, PdcCall::invoke, &c) == -2);
    gSpiRegistrationLock = nullptr;
    assert(run() == -2 && !c.calls);
    gSpiRegistrationLock = &lock;
    for (int result = -5; result <= 5; result += 5) {
        setup();
        c = {};
        c.result = result;
        assert(run() == result && c.calls == 1);
    }
    for (unsigned post = 0; post < 2; ++post) {
        for (unsigned fault = 1; fault <= 44; ++fault) {
            for (unsigned id = 512; id < 544; ++id) {
                if (fault > 6 && id != 518) continue;
                setup();
                c = {0, fault, id, -5};
                if (!post) c.disturb();
                const int why = id != 518 && fault <= 4 ? -100 - int(fault) : -2;
                assert(run() == why && c.calls == post);
            }
        }
    }
    // Each pass has two 518-only reads followed by a whole-word read.
    // Perturb just a neighboring bit in one of the four full samples.
    for (unsigned pass = 1; pass <= 4; ++pass) {
        setup();
        changedGroupRead = 3 * pass;
        c = {};
        assert(run() == -101 && c.calls == unsigned(pass > 2));
    }
    checkPeers = false;
}
// IPCC is level-triggered. Only a successful mailbox operation models
// deassertion. The fake distributor rejects any store except a single
// INTID261 disable, a conditional enable and a possible rollback disable.
struct IpccCall {
    unsigned peeks = 0, calls = 0, phase = 0, fault = 0, rwp = 0, linger = 0;
    uint32_t detail[5]{};
    bool hide = false, reject = false;
    int result = 0;
    static IpccCall *current;
    static void afterStore(unsigned n) {
        if (n == 1) delayedDisable = current->rwp;
        if (n == 1 && current->hide) pending() &= ~line.bit;
        if (n != 3) current->disturb(n == 1 ? 1 : 3);
    }
    static bool enabled() {return registers[0x120 / 4] & 0x20;}
    static uint32_t &pending() {return registers[0x220 / 4];}
    void setup() {
        *this = {};
        serviceStore = nullptr;
        checkPeers = false;
        kIpiSpiBase = 1004;
        line = lines[1];
        arrange(0x60);
        assert(!armcpu_nx_adsp_reserve(261, handler));
        for (unsigned i = 0; i <= 2; i += 2) {
            line = lines[i];
            registers[(0x80 + line.word) / 4] = line.bit;
            registers[(0x100 + line.word) / 4] = registers[(0x200 + line.word) / 4] =
                registers[(0x300 + line.word) / 4] = 0;
            registers[line.cfg / 4] = i ? line.edge : 0;
            assert(!armcpu_nx_adsp_reserve(line.id, wrong));
            peerPriority[i] = priority;
            peerRouter[i] = router;
        }
        line = lines[1];
        for (const auto &l : lines) registers[(0x100 + l.word) / 4] |= l.bit;
        pending() |= line.bit;
        gSpi[1].count = 3;
        gSpi[2].count = 1;
        gNxRscExpected = 2; // RSC rearmed after its first delivery
        checkPeers = true;
        stores = 0;
        current = this;
        serviceStore = afterStore;
    }
    void disturb(unsigned at) const {
        if (!fault || phase != at) return;
        if (fault <= 15) {
            const auto &p = lines[(fault - 1) / 5];
            const unsigned offsets[] = {0x80 + p.word, 0x100 + p.word, 0x200 + p.word,
                                        0x300 + p.word, p.cfg};
            const unsigned field = (fault - 1) % 5;
            registers[offsets[field] / 4] ^= field == 4 ? p.edge : p.bit;
            return;
        }
        switch (fault) {
        case 16: gSpi[1].count += 1ULL << 32; break; // full dispatch count, not just low bits
        case 17: ++gSpi[2].count; ++gNxRscExpected; break;
        case 18: ++gSpi[3].count; break;
        case 19: gSpi[1].handler = wrong; break;
        case 20: gSpi[1].context = &lock; break;
        case 21: gSpi[1].targetAffinity ^= 1; break;
        case 22: gSpiRoutes[261] |= 1; break;
        case 23: gSpi[0].id = 261; break;
        case 24: gNxAdspOwners[1].handler = wrong; break;
        case 25: gNxAdspOwners[1].route = 1U << 31; break;
        case 26: gNxAdspOwners[0] = {}; break;
        case 27: gNxAdspOwners[2] = {}; break;
        case 28: priority = 0; break;
        case 29: case 30: peerPriority[2 * (fault - 29)] = 0; break;
        case 31: router ^= 1; break;
        case 32: case 33: peerRouter[2 * (fault - 32)] ^= 1; break;
        case 34: kIpiSpiBase = 260; break;
        case 35: quiescing = true; break;
        case 36: gSpiUsed = ARMCPU_SPI_SLOTS + 1; break;
        case 37: control |= 1U << 31; break;
        case 38: typer = 15; break;
        case 39: gNxRscExpected = 0; break;
        case 40: gSpi[2].count += 1ULL << 32; break;
        case 41: gSpi[3].handler = gNxAdspOwners[2].handler = handler; break;
        case 42: gSpi[0] = gSpi[1]; gSpi[1].id = 240; gSpiRoutes[261] = gNxAdspOwners[1].route = 1; break;
        default: abort();
        }
    }
    static int invoke(void *context, bool commit) {
        auto &c = *static_cast<IpccCall *>(context);
        assert(&c == current && !c.calls && lock.held && stores == 1);
        assert(!enabled() && !delayedDisable);
        assert(c.detail[4] == ((pending() & line.bit) ? 0x65u : 0x61u));
        assert(!(registers[0x320 / 4] & line.bit));
        if (!commit) {
            assert(!c.peeks++ && c.detail[0] == 2);
            c.disturb(4);
            return c.reject ? -1 : 0;
        }
        assert(c.peeks == 1 && c.detail[0] == 3);
        ++c.calls;
        if (!c.result) {
            pending() &= ~line.bit;
            delayedLevel = c.linger;
        }
        c.disturb(2);
        return c.result;
    }
    int run() {
        disturb(0);
        const int rc = armcpu_nx_ipcc_receipt(handler, invoke, this, &detail);
        assert(!lock.held && calls <= peeks && peeks <= 1);
        if (!rc) assert(detail[0] == 5 && !detail[1] && detail[2] == 261 && detail[3] == 0x63);
        assert((registers[0x120 / 4] & ~line.bit) == ~line.bit);
        return rc;
    }
};
IpccCall *IpccCall::current;
static void ipcc_service() {
    IpccCall c;
    c.setup();
    assert(armcpu_nx_ipcc_receipt(nullptr, IpccCall::invoke, &c, &c.detail) == -1);
    assert(armcpu_nx_ipcc_receipt(handler, nullptr, &c, &c.detail) == -1);
    assert(armcpu_nx_ipcc_receipt(handler, IpccCall::invoke, nullptr, &c.detail) == -1);
    assert(armcpu_nx_ipcc_receipt(handler, IpccCall::invoke, &c, nullptr) == -1);
    assert(armcpu_nx_ipcc_receipt(wrong, IpccCall::invoke, &c, &c.detail) == -2);
    gSpiRegistrationLock = nullptr;
    assert(c.run() == -2 && !c.calls && !stores);
    gSpiRegistrationLock = &lock;
    for (unsigned delay = 0; delay <= 64; delay += 1) {
        c.setup();
        c.rwp = c.linger = delay;
        if (delay == 64) {
            assert(c.run() == -3 && stores == 1 && !c.calls && !c.enabled());
        } else {
            assert(c.run() == 0 && stores == 2 && c.calls == 1 && c.enabled());
            assert(!(c.pending() & line.bit) && !delayedDisable && !delayedLevel);
            assert(gSpi[1].count == 3 && gSpi[2].count == 1 && !gSpi[3].count);
        }
    }
    c.setup();
    lose = 1;
    assert(c.run() == -3 && stores == 1 && !c.calls && c.enabled());
    c.setup();
    lose = 2;
    assert(c.run() == -8 && stores == 3 && c.calls == 1 && !c.enabled());
    c.setup();
    c.linger = 64;
    assert(c.run() == -6 && stores == 1 && c.calls == 1 && !c.enabled());
    for (int result = -1; result <= 1; result += 2) {
        c.setup();
        c.result = result; // rejected mailbox source, including nonzero positive status
        assert(c.run() == -5 && stores == 1 && c.calls == 1 && !c.enabled() && (c.pending() & line.bit));
        assert(c.run() == -2 && stores == 1 && c.calls == 1);
    }
    for (int hidden = 0; hidden <= 1; ++hidden) {
        c.setup();
        c.hide = hidden;
        c.reject = true; // a missing/deasserted source is never sufficient
        assert(c.run() == -5 && c.peeks == 1 && !c.calls && !c.enabled() && stores == 1);
        assert(c.detail[0] == 2 && c.detail[1] == 7 && c.detail[4] == (hidden ? 0x61u : 0x65u));
        c.setup();
        c.hide = hidden;
        c.rwp = 63;
        assert(!c.run() && c.peeks == 1 && c.calls == 1 && c.enabled() && stores == 2);
        assert(c.detail[4] == (hidden ? 0x61u : 0x65u));
        for (unsigned fault = 1; fault <= 42; ++fault) {
            c.setup();
            c.hide = hidden;
            c.phase = 4; // any movement after first peek vetoes the ACK
            c.fault = fault;
            assert(c.run() == -4 && c.peeks == 1 && !c.calls && stores == 1);
            assert(c.detail[0] == 3 && c.detail[1] != 0);
            if (fault == 8) assert(c.detail[1] == 3 && c.detail[2] == 261 &&
                                  c.detail[3] == (hidden ? 0x65u : 0x61u));
        }
    }
    for (unsigned phase = 0; phase < 4; ++phase) {
        for (unsigned fault = 1; fault <= 42; ++fault) {
            // A stable initial count or internally consistent owner is valid.
            if (!phase && (fault == 16 || fault == 17 || fault == 41 || fault == 42)) continue;
            c.setup();
            c.phase = phase;
            c.fault = fault;
            const int rc = c.run();
            if (!phase) assert(rc == -2 && !stores && !c.calls);
            if (phase == 1) {
                if (fault == 8) {
                    assert(!rc && c.enabled() && stores == 2 && c.peeks == 1 && c.calls == 1);
                    assert(c.detail[4] == 0x61);
                    continue;
                }
                assert((rc == -3 || rc == -4) && stores == 1 && !c.calls && !c.peeks);
            }
            if (phase == 2) assert((rc == -6 || rc == -7) && stores == 1 && c.calls == 1);
            if (phase == 3) assert(rc == -8 && stores == 3 && c.calls == 1 && !c.enabled());
            if (phase && fault != 7) assert(!c.enabled());
        }
    }
    serviceStore = nullptr;
    checkPeers = false;
    IpccCall::current = nullptr;
    kIpiSpiBase = 1004;
}
static void uart_observer() {
    line = {493, 0x3c, 0x2000, 0xc78, 0x08000000, 0x6f68};
    for (unsigned value = 0; value < 128; ++value) {
        arrange(value);
        if (value & 1) {
            // Shared UART routes are still valid for the UART observer.
            gSpi[2].id = line.id;
            gSpiRoutes[line.id] = 6;
            ++gSpiUsed;
        }
        uint32_t flags = ~0u;
        assert(!armcpu_nx_uart14_irq(&flags) && flags == value && routes == 2);
        assert(!stores && !lock.held);
        assert(armcpu_nx_adsp_reserve(493, handler) && armcpu_nx_adsp_enable(493, handler, &flags));
        assert(!stores && !lock.held);
    }
    unsigned off[] = {0, 4, 0xbc, 0x13c, 0x23c, 0x33c, 0xc78, 0x6f68, 0xff00};
    for (const auto field : off) {
        arrange(0x60); changeAt = field;
        uint32_t flags = ~0u;
        assert(armcpu_nx_uart14_irq(&flags) && !flags && !stores && !lock.held);
        sleeping = 0;
    }
    arrange(0x60);
    uint32_t flags = ~0u;
    assert(armcpu_nx_uart14_irq(nullptr) && !reads && !stores);
    gSpiUsed = ARMCPU_SPI_SLOTS - 3;
    assert(armcpu_nx_uart14_irq(&flags) && !flags && !reads && !stores);
    gSpiUsed--;
    assert(!armcpu_nx_uart14_irq(&flags) && flags == 0x60 && !stores && !lock.held);
}
static void qup_poll() {
    uint64_t key=0, old=0;
    for (unsigned n=0;n<1100;++n) {
        if (n==405 || n==493 || n==499 || n==500 || n==501) continue;
        assert(armcpu_nx_qup_poll(n,1,&key) && !key && !gNxQupId && !lock.held);
    }
    const unsigned ids[]={493,405,499,500,501};
    for (unsigned n:ids) {
        line={n,4*(n/32),1u<<(n%32),0xc00+4*(n/16),2u<<(2*(n%16)),0x6000+8*n};
        for (unsigned flags=0;flags<128;++flags) {
            if (flags==0x60) continue;
            arrange(flags);
            assert(armcpu_nx_qup_poll(n,1,&key) && !key && !gNxQupId && !stores && !lock.held);
        }
        const unsigned offsets[]={0,4,0x80+line.word,0x100+line.word,0x200+line.word,
                                  0x300+line.word,line.cfg,line.router,0xff00};
        for (const auto off:offsets) {
            arrange(0x60); changeAt=off;
            assert(armcpu_nx_qup_poll(n,1,&key) && !key && !gNxQupId && !stores && !lock.held);
            sleeping=0;
        }
        arrange(0x60);
        assert(armcpu_nx_qup_poll(n,1,nullptr) && armcpu_nx_qup_poll(n,2,&key));
        assert(armcpu_nx_qup_poll(n,3,&key) && armcpu_nx_qup_poll(n,4,&key));
        kIpiSpiBase=n;
        assert(armcpu_nx_qup_poll(n,1,&key) && !key && !gNxQupId && !stores);
        kIpiSpiBase=1004;
        assert(!armcpu_nx_qup_poll(n,1,&key) && key>old && gNxQupId==n);
        assert(!armcpu_nx_qup_poll(n,2,&key));
        if (n==493) {
            uint32_t flags=0;
            assert(!armcpu_nx_uart14_irq(&flags) && flags==0x61);
        }
        for (unsigned other:ids) {
            uint64_t extra=0;
            assert(armcpu_nx_qup_poll(other,1,&extra) && !extra);
            if (n!=other) assert(armcpu_nx_qup_poll(other,3,&key));
        }
        assert(armcpu_nx_qup_poll(n,1,&key));
        assert(armcpu_nx_qup_poll(n,3,&old));
        reject(n);
#ifdef NX_GENERIC_SPI_TEST
        exclusive(n);
#endif
        for (unsigned flags=0;flags<128;++flags) {
            if (flags==0x60) continue;
            arrange(flags);
            assert(armcpu_nx_qup_poll(n,2,&key) && armcpu_nx_qup_poll(n,3,&key));
            assert(gNxQupId==n && key==gNxQupSequence && !stores && !lock.held);
        }
        arrange(0x60);
        old=key;
        assert(!armcpu_nx_qup_poll(n,3,&key) && !key && !gNxQupId);
        assert(armcpu_nx_qup_poll(n,2,&old) && armcpu_nx_qup_poll(n,3,&old));
        assert(!armcpu_nx_qup_poll(n,1,&key) && key>old);
        assert(armcpu_nx_qup_poll(n,3,&old));
        old=key;
        assert(!armcpu_nx_qup_poll(n,3,&key) && !key && !gNxQupId && !stores && !lock.held);
    }
    gNxQupSequence=UINT64_MAX;
    assert(armcpu_nx_qup_poll(501,1,&key) && !key && !gNxQupId && !stores);
    gNxQupSequence=0;
}
int main() {
    qup_poll();
#ifdef NX_GENERIC_SPI_TEST
    sharing();
#endif
    pdc_guard();
    ipcc_service();
    uart_observer();
    line = lines[2];
    arrange();
    for (unsigned id = 0; id < 1100; ++id)
        if (id != 37 && id != 261 && id != 518) reject(id);
    reject(UINT32_MAX);
    uint64_t route = ~0ULL;
    uint32_t flags = ~0U;
    assert(armcpu_nx_adsp_irq(518, nullptr, &route) < 0 && !route);
    assert(armcpu_nx_adsp_irq(518, &flags, nullptr) < 0 && !flags);
    gSpiRegistrationLock = nullptr; reject(518); gSpiRegistrationLock = &lock;
    gDist = 0; reject(518); gDist = 0x17100000;
    quiescing = true; reject(518); quiescing = false;
    volatile uint32_t *guards[] = {&gBootRegistered, &gGicShared, &armcpu_gic_ready, &gCoreOnlineMask,
                                   &gSleepDeepPending, &gSpiSleepPendingRestore, &gSpiParkedToBoot, &sleeping};
    for (auto p : guards) {
        *p ^= 1; reject(518); *p ^= 1;
    }
    gBootLogicalId = ARMCPU_SMP_SLOTS; reject(518); gBootLogicalId = 0;
    gSpiRoutes[518] = 1; reject(518); gSpiRoutes[518] = 0;
    gSpi[0].id = 518; reject(518); gSpi[0].id = 240;
    gSpiUsed = ARMCPU_SPI_SLOTS - 1; reject(518);
    gSpiUsed = ARMCPU_SPI_SLOTS; reject(518);
    gSpiUsed = ARMCPU_SPI_SLOTS + 1; reject(518);
    assert(!reads && !routes);
    gSpiUsed = ARMCPU_SPI_SLOTS - 2; reject(518);
    gSpiUsed = ARMCPU_SPI_SLOTS - 3; check(0);
    // The remaining capacity check follows registration of IPCC, then RSC.
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned id = i == 0 ? 261 : i == 1 ? 37 : 518;
        gSpi[gSpiUsed].id = id;
        gSpiRoutes[id] = 1U << gSpiUsed;
        ++gSpiUsed;
        reads = routes = 0;
        check(i == 2 ? 1 : 0);
        if (i < 2) { ++gSpiUsed; reject(518); --gSpiUsed; }
    }

    for (const auto &l : lines) {
        line = l;
        for (unsigned value = 0; value < 128; ++value) {
            arrange(value);
            check(value);
        }
        const unsigned fields[] = {0, 4, 0x80 + l.word, 0x100 + l.word, 0x200 + l.word,
                                   0x300 + l.word, l.cfg, l.router, 0xff00};
        for (auto off : fields) {
            arrange(); changeAt = off; reject(l.id);
            sleeping = 0;
        }
        arrange(); typer = l.id / 32 - 1; reject(l.id); assert(!routes);
        arrange(); typer = l.id / 32; check(0);
        arrange(); typer = UINT32_MAX; reject(l.id);
        arrange(); control |= 1U << 31; reject(l.id);
        arrange(); control &= ~16U; reject(l.id);
        arrange(); control &= ~2U; reject(l.id);
        arrange(); router = UINT64_MAX; reject(l.id);
        arrange(); router = gBootAffinity | (1U << 31); check(0); // IRM
    }
    reservations();
    rsc_rearm();
    sleepFlag = nullptr; // weak import absent
    gBootAffinity = 0;
    arrange(64); check(64); // route matches numerically, no Group 1 evidence
    return 0;
}
