// SPDX-License-Identifier: BSD-2-Clause-Patent
// The probe and nx_wifi::Loader are real. All MMIO stays in these arrays.
#include "NxWifiLoader.h"
#include "NxWifiDma.h"
#include <assert.h>

constexpr uint32_t pci = 0x110717cb, tcsr = 0x40170200, MiB = 1u << 20;
constexpr uint32_t command = 0x0400, savedBar = 0xabcd0000, savedHigh = 0x12345678;
static volatile uint32_t *gCfg, *gDbi;
static uint32_t gBar0, native_wifi_stats[29], native_wifi_ep[16], native_wifi_mhi[16];
static nx_wifi::Loader nxLoader;
static uint32_t atu[0x400 / 4], cfg[16], dbi[16], mmio[0x20000 / 4];
static uint32_t mask, version, level, mappedBytes;
static uint32_t nx_wifi_src, nx_wifi_sub, useLinux;
static unsigned maps, releases, reads, stackCalls, mhiCalls;
static bool failMap, lostDevice;
namespace nx_wcn_dma {
static bool enabled, verified;
static bool requested() { return enabled; }
static bool ready() { return verified; }
}
struct Window { volatile uint32_t *va; };

// Model optional weak imports separately from the values they expose.
static uint8_t buffer, *va;
static uint32_t stream, bytes, iova;
static uint32_t atos[8];
static uint8_t **vaSymbol;
static volatile uint32_t *streamSymbol, *bytesSymbol, *iovaSymbol;
static volatile uint32_t (*atosSymbol)[8];
#define native_ufs_extra_va (*vaSymbol)
#define native_ufs_extra_stream (*streamSymbol)
#define native_ufs_extra_bytes (*bytesSymbol)
#define native_ufs_extra_iova (*iovaSymbol)
#define native_ufs_extra_atos (*atosSymbol)

static void IODelay(unsigned) { assert(false); }
static uint32_t readBarMask(volatile uint32_t *c) {
    assert(c == cfg && c[4] == 0xffffffff && !(c[1] & 6));
    return mask;
}
static bool mapWindow(Window &bar, uint64_t base, uint64_t size) {
    assert(!maps && !bar.va && cfg[1] == (command | 2));
    assert(gCfg == cfg && gDbi == dbi && gBar0 == cfg[4]);
    assert(base == (cfg[4] & ~0xfu) && size <= 2 * MiB);
    ++maps;
    mappedBytes = uint32_t(size);
    if (lostDevice) cfg[0] = 0xffffffff;
    if (!failMap) bar.va = mmio;
    return !failMap;
}
static void release(Window &bar) {
    assert(maps == 1 && !releases && bar.va == (failMap ? nullptr : mmio));
    ++releases;
    bar = {};
}
static bool PE_parse_boot_argn(const char *arg, uint32_t *value, size_t size) {
    if (!strcmp(arg, "nx-lfw")) {
        assert(!(cfg[1] & 4) && size == sizeof(useLinux));
        *value = useLinux;
        return true;
    }
    assert(!strcmp(arg, "wifi") && size == sizeof(level) && !(cfg[1] & 4));
    *value = level;
    return true;
}
static uint32_t chipRead(volatile uint32_t *m, uint32_t reg) {
    assert(m == mmio && reg == 0x1b00000 && cfg[1] == (command | 2));
    assert(!reads && !releases);
    ++reads;
    return version;
}
static void checkDriver(volatile uint32_t *m) {
    assert(m == mmio && reads == 1 && !releases && !mhiCalls && !stackCalls);
    assert(nxLoader.matched && nxLoader.pci == pci && nxLoader.tcsr == tcsr);
    assert(cfg[1] == (command | 6) && native_wifi_ep[3] == cfg[1]);
}
static void wifiStack(volatile uint32_t *m, uint64_t size) {
    checkDriver(m);
    assert(level == 5 && size == mappedBytes);
    ++stackCalls;
}
static void mhiBring(volatile uint32_t *m, uint64_t size) {
    checkDriver(m);
    assert((level == 3 || level == 4) && size == 0x20000);
    ++mhiCalls;
}
#include "Endpoint.inc"

static void reset(uint32_t stage = 5) {
    nx_wcn_dma::enabled = nx_wcn_dma::verified = false;
    memset(atu, 0, sizeof atu);
    memset(dbi, 0, sizeof dbi);
    memset(native_wifi_stats, 0, sizeof native_wifi_stats);
    memset(native_wifi_ep, 0, sizeof native_wifi_ep);
    memset(native_wifi_mhi, 0, sizeof native_wifi_mhi);
    gCfg = gDbi = nullptr;
    gBar0 = 0;
    nxLoader = {};
    useLinux = nx_wifi_src = nx_wifi_sub = 0;
    cfg[0x2c / 4] = pci;
    cfg[0] = pci;
    cfg[1] = 0xf0000000 | command; // status bits must not be written back
    cfg[4] = savedBar;
    cfg[5] = savedHigh;
    mask = 0xffe00004; // 64-bit, 2 MiB
    version = tcsr;
    level = stage;
    stream = 1u << 31;
    va = &buffer;
    bytes = 96 * MiB;
    atos[0] = bytes / 4096;
    atos[1] = atos[2] = atos[3] = 0;
    // The remaining fields are diagnostic PAR and physical addresses.
    atos[4] = atos[6] = 0x200000;
    atos[5] = atos[7] = 1;
    iova = 0xa0000000;
    vaSymbol = &va;
    streamSymbol = &stream;
    bytesSymbol = &bytes;
    iovaSymbol = &iova;
    atosSymbol = &atos;
    maps = releases = reads = stackCalls = mhiCalls = mappedBytes = 0;
    failMap = lostDevice = false;
    mmio[0x28 / 4] = 0x100;
    mmio[0x100 / 4] = 3;
    mmio[0x104 / 4] = 7;
}

static void rejectEarly() {
    const uint32_t oldCommand = cfg[1];
    endpointProbe(atu, cfg, dbi);
    assert(!maps && !reads && !stackCalls && !mhiCalls);
    assert(cfg[1] == oldCommand && cfg[4] == savedBar && cfg[5] == savedHigh);
}
static void rejectMapped(int error = -11) {
    endpointProbe(atu, cfg, dbi);
    assert(maps == 1 && releases == 1 && !stackCalls && !mhiCalls);
    assert(!(cfg[1] & 4) && native_wifi_mhi[0] == uint32_t(error));
    assert(nxLoader.matched == (error == -11));
}
static void checkRejections() {
    const uint32_t badIds[] = {0, 0xffffffff, 0x110317cb, 0x11071234};
    for (auto id : badIds) {
        reset();
        cfg[0] = id;
        rejectEarly();
        assert(native_wifi_stats[0] == uint32_t(-18) && !atu[0x204 / 4] && !dbi[8]);
    }
    for (unsigned bits = 2; bits <= 6; bits += 2) {
        reset();
        cfg[1] |= bits;
        rejectEarly();
        assert(native_wifi_stats[0] == uint32_t(-18) && !atu[0x204 / 4] && !dbi[8]);
    }
    // Missing, all ones, too large, too small, non-power-of-two, I/O and reserved types.
    const uint32_t badMasks[] = {0, 0xffffffff, 0xfc000000, 0xfff80000, 0xffd00000,
                                 0xffe00001, 0xffe00002, 0xffe00006};
    for (auto bad : badMasks) {
        reset();
        mask = bad;
        rejectEarly();
        assert(native_wifi_ep[1] == bad);
    }
    reset(); failMap = true; rejectMapped(0); assert(!reads);
    reset(); lostDevice = true; rejectMapped(-13); assert(!reads);
    for (unsigned stage = 3; stage <= 5; ++stage) {
        reset(stage); version = 0x40170100; rejectMapped(-13); assert(reads == 1);
        reset(stage); stream = 1; rejectMapped();
        reset(stage); va = nullptr; rejectMapped();
        reset(stage); iova += 2 * MiB; rejectMapped();
        reset(stage); iova = 0x10000000; rejectMapped(); // tablet
        reset(stage); iova = 0x90000000; rejectMapped(); // USB
        reset(stage); streamSymbol = nullptr; rejectMapped();
        reset(stage); vaSymbol = nullptr; rejectMapped();
        reset(stage); iovaSymbol = nullptr; rejectMapped();
        reset(stage); bytesSymbol = nullptr; rejectMapped();
        reset(stage); atosSymbol = nullptr; rejectMapped();
        reset(stage); --atos[0]; rejectMapped();
        reset(stage); ++atos[0]; rejectMapped();
        reset(stage); atos[1] = 1; rejectMapped(); // fault
        reset(stage); atos[2] = 1; rejectMapped(); // wrong physical page
        reset(stage); atos[3] = 0xdead0000; rejectMapped(); // timed out
        const uint32_t badSizes[] = {0, 94 * MiB, 97 * MiB, 128 * MiB - 1, 130 * MiB};
        for (auto bad : badSizes) {
            reset(stage); bytes = bad; atos[0] = bad / 4096; rejectMapped();
        }
    }
    reset(2); rejectMapped();
    reset(6); rejectMapped();
}

int main() {
    checkRejections();
    reset(); useLinux = 1;
    endpointProbe(atu, cfg, dbi);
    assert(stackCalls == 1 && nxLoader.linuxFw && nx_wifi_src == 1 && nx_wifi_sub == pci);
    reset(); useLinux = 1; cfg[0x2c / 4] ^= 1; rejectMapped(-13);
    reset(); useLinux = 2; rejectMapped(-13);
    reset(4); useLinux = 1; rejectMapped(-13);
    for (unsigned stage = 3; stage <= 5; ++stage) {
        reset(stage);
        nx_wcn_dma::enabled = true;
        nx_wcn_dma::verified = stage != 5;
        rejectMapped(); // no fallback to the legacy sweep
    }
    reset();
    nx_wcn_dma::enabled = nx_wcn_dma::verified = true;
    atosSymbol = nullptr;
    streamSymbol = nullptr;
    vaSymbol = nullptr;
    endpointProbe(atu, cfg, dbi);
    assert(stackCalls == 1 && !mhiCalls && releases == 1);
    for (unsigned stage = 3; stage <= 5; ++stage) {
        reset(stage);
        bytes = stage == 3 ? 96 * MiB : stage == 4 ? 112 * MiB : 128 * MiB;
        atos[0] = bytes / 4096;
        endpointProbe(atu, cfg, dbi);
        assert(atu[0x204 / 4] == (1u << 31) && dbi[8] == 0x63f06030);
        assert(cfg[4] == 0x60400004 && !cfg[5] && mappedBytes == 2 * MiB);
        assert(native_wifi_ep[0] == 4 && releases == 1);
        assert(stackCalls == (stage == 5) && mhiCalls == (stage != 5));
        if (stage != 5) assert(native_wifi_ep[12] == 0x30007);
    }
    reset();
    mask = 0xfff00000; // 32-bit, 1 MiB, leave the adjacent BAR alone.
    endpointProbe(atu, cfg, dbi);
    assert(cfg[4] == 0x60300000 && cfg[5] == savedHigh && mappedBytes == MiB);
    assert(stackCalls == 1 && releases == 1);
    reset();
    mask = 0xffc00004; // 4 MiB BAR, limited to the 2 MiB driver mapping.
    endpointProbe(atu, cfg, dbi);
    assert(stackCalls == 1 && mappedBytes == 2 * MiB && releases == 1);
    const uint32_t badBhi[] = {0, 0x20000 - 0x40};
    for (auto bhi : badBhi) {
        reset(4); mmio[0x28 / 4] = bhi;
        endpointProbe(atu, cfg, dbi);
        assert(!mhiCalls && !stackCalls && releases == 1);
    }
}
