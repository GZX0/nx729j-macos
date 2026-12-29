// SPDX-License-Identifier: BSD-2-Clause-Patent
// No write primitives, interrupt actions, allocations or real MMIO.
#include <assert.h>
#include <stdint.h>
#include <string.h>

struct IOLock { bool held; };
struct ArmCpuSpi { uint32_t id; };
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

#include "Reader.inc"

static void arrange(unsigned value = 0) {
    reads = routes = flips = 0;
    changeAt = UINT32_MAX;
    control = 0x12;
    typer = 31;
    memset(gSpiRoutes, 0, sizeof gSpiRoutes);
    memset(gSpi, 0, sizeof gSpi);
    gSpiUsed = (value & 1U) ? 3 : 1;
    gSpi[0].id = 240;
    if (value & 1U) {
        gSpi[1].id = gSpi[2].id = line.id;
        gSpiRoutes[line.id] = 6;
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

int main() {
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
    sleepFlag = nullptr; // weak import absent
    gBootAffinity = 0;
    arrange(64); check(64); // route matches numerically, no Group 1 evidence
}
