// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned wireProfile;
#if NX729J_WCN
#include "NxWcnSnapshot.h"
#include "NxWcnRails.h"
#include "NxWcnDrv2.h"
static unsigned drvLocks, drvUnlocks;
static bool grantDrv;
static bool (*sm8550_apps_smmu_lock)() = [] { ++drvLocks; return grantDrv; };
static void (*sm8550_apps_smmu_unlock)() = [] { ++drvUnlocks; };
struct AppsSmmuLock {
    bool held = sm8550_apps_smmu_lock();
    bool ready() const { return held; }
    ~AppsSmmuLock() { if (held) sm8550_apps_smmu_unlock(); }
};
#endif

using IOOptionBits = unsigned;
using wait_result_t = int;
using thread_t = void *;
constexpr int KERN_SUCCESS = 0;
constexpr IOOptionBits kIOMapInhibitCache = 1, kIOMapReadOnly = 2;
struct Window { bool map; volatile uint32_t *va; };
static volatile uint32_t native_wifi_stats[29];
static uint32_t gccRegs[0x80000 / 4], tlmmRegs[0x64000 / 4], rootRegs[0x3000 / 4];
static uint32_t savedGcc[0x80000 / 4], savedTlmm[0x64000 / 4];
static unsigned stage, starts, maps, releases, failMap, macs, powers, lines;
static bool powerExperiment;
static bool present, failThread;
static char logLines[5][128];
static unsigned rails, railQueries, frees;
static bool outOfMemory;
static uint32_t cmdDb[0x20000 / 4], rsc[0x2000 / 4], dbCopy[0x20000 / 4];
static unsigned allocations, logQueries, btWorkers, watchers;
static volatile uint64_t native_bluetooth_stats[32];
struct { uint32_t started; unsigned log; } bt;
char *native_bluetooth_boot_text;
bool address() { ++macs; return true; }
void *IOMallocData(size_t n) {
    ++allocations;
    return rails == 1 && n == sizeof dbCopy && !outOfMemory ? dbCopy : nullptr;
}
void IOFreeData(void *p, size_t n) {
    assert(p == dbCopy && n == sizeof dbCopy);
    ++frees;
}
void worker(void *, wait_result_t) { ++btWorkers; }
void processWatch(void *, wait_result_t) { ++watchers; }

bool PE_parse_boot_argn(const char *arg, unsigned *value, size_t length) {
    assert(length == sizeof *value);
    if (!strcmp(arg, "nx-rails")) {
        ++railQueries;
        *value = rails;
        return rails != 0;
    }
#if NX729J_WCN
    if (!strcmp(arg, "nx-kiwi")) { *value = wireProfile; return wireProfile != 0; }
    if (!strcmp(arg, "adsp")) { *value = 0; return true; }
    if (!strcmp(arg, "nx-acm")) return false;
    if (!strcmp(arg, "nx-wcn-power")) { *value = powerExperiment ? 1u : 0u; return powerExperiment; }
#endif
    if (!strcmp(arg, "log-bluetooth")) {
        ++logQueries;
        *value = 2;
        return true;
    }
    assert(!strcmp(arg, "wifi") || !strcmp(arg, "bluetooth"));
    *value = stage;
    return present;
}
int kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *thread) {
    ++starts;
    if (failThread) return -1;
    *thread = &starts;
    fn(arg, 0);
    return KERN_SUCCESS;
}
void thread_deallocate(thread_t t) { assert(t == &starts); }
thread_t current_thread() { return &starts; }
void thread_set_thread_name(thread_t, const char *) {}
void publishMac() { ++macs; }
void bringUp(Window &, Window &) { ++powers; }
void IOLog(const char *format, ...) {
    assert(lines < sizeof logLines / sizeof logLines[0]);
    va_list args;
    va_start(args, format);
    int n = vsnprintf(logLines[lines], sizeof logLines[0], format, args);
    va_end(args);
    assert(n > 0 && (unsigned)n < sizeof logLines[0]);
    ++lines;
}

bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits opts = kIOMapInhibitCache) {
    ++maps;
    w.map = true;  // A failed mapping can still own a reference.
    if (NX729J_WCN && stage == 1) {
        assert(opts == (kIOMapReadOnly | kIOMapInhibitCache));
        assert(maps <= (rails == 1 ? 4u : 2u));
        if (maps == 1) assert(base == 0x100000 && size == sizeof gccRegs);
        else if (maps == 2) assert(base == 0xf14c000 && size == 0x18000);
        else if (base == 0x81c60000) assert(maps == 3 && !outOfMemory && size == sizeof cmdDb);
        else assert(base == 0x17a20000 && maps == (outOfMemory ? 3u : 4u) &&
                    size == (NX729J_WCN && wireProfile == 4 ? sizeof rsc : 0x1000));
    } else assert(opts == kIOMapInhibitCache);
    if (maps == failMap) return false;
    if (base == 0x100000) w.va = gccRegs;
    else if (base == 0xf14c000) w.va = tlmmRegs + 0x4c000 / 4;
    else if (base == 0x81c60000) w.va = cmdDb;
    else if (base == 0x17a20000) w.va = rsc;
    else if (base == 0xf100000) w.va = tlmmRegs;
    else {
        assert(base == 0x1c00000 || base == 0x60000000);
        w.va = rootRegs;
    }
    return true;
}
void release(Window &w) {
    if (w.map) ++releases;
    w = {};
}

#if NX729J_WCN
static void nxStageKiwi() {}
static bool nxWcnPowerExperimentEnabled();
static volatile int32_t nx_wifi_dma_status;
static volatile uint32_t native_wifi_mhi[16];
static unsigned sleeps;
static void IOSleep(unsigned n) { assert(n == 50); ++sleeps; }
namespace nx_wcn_dma {
static bool enabled;
static bool requested() { return enabled; }
static bool ready() { return nx_wifi_dma_status == 2; }
}
#endif
#include "WcnProbe.inc"

static void reset() {
    for (auto &v : native_wifi_stats) v = 0;
    for (auto &v : native_bluetooth_stats) v = 0;
#if NX729J_WCN
    nx_wcn_dma::enabled = false;
    nx_wifi_dma_status = 0;
    native_wifi_mhi[0] = 0;
    sleeps = 0;
    for (auto &v : nx_bt_uart_pins) v = 0;
    for (auto &v : nx_wcn_pins) v = 0;
    for (auto &v : nx_wcn_gcc) v = -1;
#endif
    bt = {};
    rails = railQueries = frees = 0;
    outOfMemory = false;
    allocations = logQueries = btWorkers = watchers = 0;
    starts = maps = releases = failMap = macs = powers = lines = 0;
    present = true;
    failThread = false;
    stage = 1;
    powerExperiment = false;
}

#if NX729J_WCN
#include "nx729j_wcn_rails.h"
#endif

static void checkBluetooth() {
    const unsigned args[] = {0, 1, 2, UINT32_MAX};
    for (unsigned value : args) {
        reset();
        stage = value;
        present = false;
        sheng_bluetooth_probe();
        assert(!starts && !macs && !native_bluetooth_stats[0]);
        present = true;
        sheng_bluetooth_probe();
        sheng_bluetooth_probe();
        if (NX729J_WCN || !value) {
            assert(!bt.started && !logQueries && !allocations && !macs && !starts && !btWorkers && !watchers);
            assert(!maps && !powers && !lines && !native_wifi_stats[0]);
            assert(native_bluetooth_stats[0] == (value ? 3u : 0u));
            assert((int64_t)native_bluetooth_stats[1] == (value ? -ENOTSUP : 0));
        } else {
            assert(bt.started && macs == 1 && logQueries == 1 && allocations == 1);
            assert(starts == 2 && btWorkers == 1 && watchers == 1);
        }
    }
}

int main() {
#if NX729J_WCN
    for (auto v : nx_wcn_gcc) assert(v == -1);
#endif
    checkBluetooth();
    reset();
    present = false;
    sheng_wifi_probe();
    present = true;
    stage = 0;
    sheng_wifi_probe();
    if (NX729J_WCN) {
        for (stage = 2; stage <= 6; ++stage) sheng_wifi_probe();
        stage = UINT32_MAX;
        sheng_wifi_probe();
        assert(!starts && !maps && !powers);
        for (unsigned value = 2; value <= 5; ++value) {
            reset();
            stage = value;
            powerExperiment = true;
            sheng_wifi_probe();
            assert(starts == 1 && powers == 1 && maps == 2 && releases == 2);
        }
#if NX729J_WCN
        const int status[] = {-20, -3, 0, 1, 2};
        for (int state : status) {
            reset();
            stage = 5;
            powerExperiment = nx_wcn_dma::enabled = true;
            nx_wifi_dma_status = state;
            sheng_wifi_probe();
            assert(starts == 1 && sleeps == ((state == 0 || state == 1) ? 300u : 0u));
            if (state == 2) assert(maps == 2 && powers == 1 && macs == 1);
            else assert(!maps && !macs && !powers && int32_t(native_wifi_stats[0]) == -20 &&
                        int32_t(native_wifi_mhi[0]) == -11);
        }
#endif
        reset();
        powerExperiment = true;
        stage = 6;
        sheng_wifi_probe();
        assert(!starts && !powers);
        reset();
    }
    assert(!starts && !maps && !lines && !native_wifi_stats[0]);
#if NX729J_WCN
    for (auto v : nx_bt_uart_pins) assert(!v);
#endif
    reset();
    failThread = true;
    sheng_wifi_probe();
    assert((int32_t)native_wifi_stats[0] == -7 && !maps);
    for (unsigned failure = 1; failure <= 2; ++failure) {
        reset();
        rails = 1;
        failMap = failure;
        sheng_wifi_probe();
        assert((int32_t)native_wifi_stats[0] == -1 && maps == failure && releases == maps && !lines);
        for (unsigned i = 1; i < 29; ++i) assert(!native_wifi_stats[i]);
#if NX729J_WCN
        for (auto v : nx_bt_uart_pins) assert(!v);
        for (auto v : nx_wcn_gcc) assert(v == -1);
#endif
    }
    if (!NX729J_WCN) {
        reset();
        gccRegs[0x6b004 / 4] = 0x80000000u;
        sheng_wifi_probe();
        assert(macs == 1 && maps == 4 && releases == maps && native_wifi_stats[0] == 3);
        reset();
        stage = 2;
        sheng_wifi_probe();
        assert(powers == 1 && releases == maps);
        return 0;
    }

    gccRegs[0x52008 / 4] = 0x52;
    gccRegs[0x52000 / 4] = 0x11223344;
    const unsigned pins[] = {80, 81, 82, 83, 94, 95, 96, 76, 77, 78, 79};
    const unsigned io[] = {1, 0, 2, 3, 3, 0, 1, 3, 2, 0, 1};
    for (unsigned i = 0; i < sizeof pins / sizeof pins[0]; ++i) {
        unsigned at = pins[i] * 0x1000 / 4;
        tlmmRegs[at] = 0xfffffc00u | (0x200 + i);
        tlmmRegs[at + 1] = 0xfffffffcu | io[i];
    }
    memcpy(savedTlmm, tlmmRegs, sizeof savedTlmm);
    for (unsigned powered = 0; powered <= 1; ++powered) {
        reset();
        gccRegs[0x6b004 / 4] = powered << 31;
        gccRegs[0x6b038 / 4] = gccRegs[0x6b054 / 4] = powered ? 0 : 0x80000000u;
        memcpy(savedGcc, gccRegs, sizeof savedGcc);
        sheng_wifi_probe();
        sheng_wifi_probe();
        assert(starts == 1 && maps == 2 && releases == maps && !macs && !powers);
        assert(!allocations && !frees);
        assert(!memcmp(savedGcc, gccRegs, sizeof savedGcc) && !memcmp(savedTlmm, tlmmRegs, sizeof savedTlmm));
        assert(native_wifi_stats[0] == 2 && native_wifi_stats[1] == 0x52 && native_wifi_stats[2] == 0x11223344);
        assert(native_wifi_stats[3] == (powered << 31) && native_wifi_stats[4] == (powered ? 0u : 0x204u));
        assert(native_wifi_stats[5] == 0x030201);
        for (unsigned i = 6; i < 29; ++i) assert(!native_wifi_stats[i]);
        assert(lines == 3);
        assert(strstr(logLines[0], "wlan_en80=200/1 bt_en81=201/0 bt_sw82=202/2 wlan_sw83=203/3"));
        assert(strstr(logLines[1], "perst94=204/3 clkreq95=205/0 wake96=206/1"));
        assert(!strcmp(logLines[2], "NXWCN uart14 cfg/io cts76=207/3 rts77=208/2 tx78=209/0 rx79=20a/1\n"));
#if NX729J_WCN
        const uint32_t expected[] = {0x30207, 0x20208, 0x00209, 0x1020a};
        static_assert(sizeof nx_bt_uart_pins == sizeof expected);
        for (unsigned i = 0; i < 4; ++i) assert(nx_bt_uart_pins[i] == expected[i]);
        for (unsigned i = 0; i < 7; ++i) assert(nx_wcn_pins[i] == ((0x200 + i) | (io[i] << 16)));
        for (auto v : nx_wcn_gcc) assert(v == -1);
#endif
    }
#if NX729J_WCN
    checkRails();
#endif
}
