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
constexpr unsigned ARMCPU_SMP_SLOTS = 16, ARMCPU_SPI_SLOTS = 24, kIpiSpiBase = 1004;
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
static unsigned stores, lose, newPending, quiesceAt;
static uint32_t read32(uintptr_t base, unsigned off) {
    assert(lock.held && base == 0x17100000);
    ++reads;
    const bool flip = off == changeAt && ++flips == 2;
    if (!off) return control ^ (flip ? 1U << 31 : 0);
    if (off == 4) return typer ^ (flip ? 1U : 0);
    assert(off == 0x80 + line.word || off == 0x100 + line.word || off == 0x200 + line.word ||
           off == 0x300 + line.word || off == line.cfg);
    return registers[off / 4] ^ (flip ? (off == line.cfg ? line.edge : line.bit) : 0);
}
static uint64_t read64(uintptr_t base, unsigned off) {
    assert(lock.held && base == 0x17100000 && off == line.router);
    ++routes;
    if (routes == 2 && changeAt == 0xff00) sleeping = 1;
    return router ^ ((routes == 2 && changeAt == off) ? 1ULL : 0ULL);
}

static bool store() {
    assert(lock.held);
    ++stores;
    if (stores == newPending) registers[(0x200 + line.word) / 4] |= line.bit;
    if (stores == quiesceAt) quiescing = true;
    return stores != lose;
}
static uint8_t read8(uintptr_t base, unsigned off) {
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
    if (off == line.cfg) {
        assert((value ^ registers[off / 4]) == line.edge);
        assert(bool(value & line.edge) == (line.id == 518));
        if (store()) registers[off / 4] = value;
        return;
    }
    assert(value == line.bit && (off == 0x100 + line.word || off == 0x180 + line.word));
    assert(gSpiRoutes[line.id] && gSpiUsed == 2 && gSpi[1].id == line.id && gSpi[1].handler);
    auto &enabled = registers[(0x100 + line.word) / 4];
    if (store()) enabled = off == 0x100 + line.word ? enabled | line.bit : enabled & ~line.bit;
}

#include "Reader.inc"
#ifdef NX_GENERIC_SPI_TEST
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnNotReady, kIOReturnBadArgument, kIOReturnExclusiveAccess,
       kIOReturnNoResources, kIOReturnTimeout };
static IOLock *spiRegistrationLock() { return gSpiRegistrationLock; }
static unsigned gSpiRrCursor, armcpu_spi_retargeted;
static uint64_t spiSelectAffinity(unsigned, uint32_t *) { abort(); }
static bool waitClear(uintptr_t, unsigned, unsigned) { abort(); }
#include "Generic.inc"
#endif

static void arrange(unsigned value = 0) {
    stores = lose = newPending = quiesceAt = 0;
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
int main() {
#ifdef NX_GENERIC_SPI_TEST
    sharing();
#endif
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
    sleepFlag = nullptr; // weak import absent
    gBootAffinity = 0;
    arrange(64); check(64); // route matches numerically, no Group 1 evidence
}
