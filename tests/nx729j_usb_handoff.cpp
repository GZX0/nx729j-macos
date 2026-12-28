// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbHandoff.h"
#include "NxUsbWire.h"
#include "NxUsbSelect.h"
#include <assert.h>
#include <string.h>

using namespace nx_usb;

struct Word { uint64_t pa; uint32_t value; };
constexpr Word clocks[] = {
    {0x139008, 0x10000}, {0x15001c, 0x10000},
    {0x139000, 0}, {0x112000, 0}, {0x150000, 0}, {0x150008, 0},
    {0x139018, 1}, {0x139088, 1}, {0x13908c, 1}, {0x139028, 1}, {0x139024, 1},
    {0x139060, 1}, {0x139064, 1}, {0x139068, 1}, {0x13906c, 0},
    {0x1fd5108, 1}, {0x1fd5118, 1}
};
constexpr Word controller[] = {
    {0xa60c120, 0x33310000}, {0xa60c110, 2u << 12}, {0xa60c140, 0x408002},
    {0xa60c14c, 0x210005}, {0xa60c704, 0}, {0xa60c70c, 1u << 22}
};
constexpr unsigned n = sizeof clocks / sizeof *clocks;

struct Trace {
    unsigned calls = 0, regs = 0, fail = 0;
    uint64_t changed = 0;
    uint32_t value = 0;
    unsigned after = 0;
    Report run() {
        return sample([&](uint64_t pa, uint32_t &out) {
            assert(!fail || calls < fail);
            ++calls;
            if (calls == fail) return false;
            auto emit = [&](const Word &item) {
                out = pa == changed && calls > after ? value : item.value;
                return true;
            };
            for (const auto &item : clocks) if (pa == item.pa) return emit(item);
            assert(calls > 2 * n);
            for (const auto &item : controller) if (pa == item.pa) {
                ++regs;
                return emit(item);
            }
            assert(false); // no other MMIO, including event buffers or endpoints
            return false;
        });
    }
};

static Report changed(uint64_t pa, uint32_t value, unsigned after = 0) {
    Trace t{};
    t.changed = pa;
    t.value = value;
    t.after = after;
    auto r = t.run();
    if (r.state == ClocksUnavailable && after <= n) assert(t.regs == 0);
    return r;
}

// Exercise the actual XNU mapping and publication wrapper on synthetic MMIO.
#include "NxWcnSnapshot.h"
constexpr uint64_t kGcc = 0x100000;
using IOOptionBits = unsigned;
constexpr IOOptionBits kIOMapReadOnly = 4, kIOMapInhibitCache = 8;
struct Window { volatile uint32_t *va; };
static uint32_t gcc[nx_wcn::gccBytes / 4], refs[0x4000 / 4], dwc[0x4000 / 4];
static uint32_t scratch[0x4000 / 4];
alignas(4096) static uint32_t smmu[0xd0000 / 4];
static unsigned scenario, maps, releases, acquired, dropped;
static bool lock() { ++acquired; return scenario != 14; }
static void unlock() { ++dropped; }
static bool (*sm8550_apps_smmu_lock)() = lock;
static void (*sm8550_apps_smmu_unlock)() = unlock;
struct AppsSmmuLock {
    bool locked = sm8550_apps_smmu_lock();
    bool ready() const { return locked || !sm8550_apps_smmu_lock; }
    ~AppsSmmuLock() { if (locked) sm8550_apps_smmu_unlock(); }
};
static bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits flags) {
    assert(!w.va && flags == (kIOMapInhibitCache | kIOMapReadOnly));
    assert(!releases && maps < 4); // no later Apps SMMU mapping
    const uint64_t bases[] = {kGcc, 0x1fd4000, 0xa60c000, 0xa6f8000};
    uint32_t *const buffers[] = {gcc, refs, dwc, scratch};
    assert(base == bases[maps] && size == (maps ? sizeof refs : sizeof gcc));
    ++maps;
    if ((maps <= 3 && maps == scenario) || (maps == 4 && scenario == 11)) return false;
    w.va = buffers[maps - 1];
    return true;
}
static void release(Window &w) {
    if (w.va) ++releases;
    w = {};
}

// The UFS callback is synchronous. Hold the requested continuation until the
// test explicitly lets it run, so an early mapping or owner call is visible.
constexpr unsigned preflight = 18, conflictingOwner = 19, failedStart = 20, conflictingWifi = 21;
static bool PE_parse_boot_argn(const char *key, unsigned *value, unsigned size) {
    assert(size == sizeof *value);
    if (scenario < preflight) return false;
    struct Arg { const char *key; unsigned value; };
    const Arg args[] = {
        {"nx-acm-preflight", 1}, {"wifi", scenario == conflictingWifi ? 5u : 0u},
        {"nx-kiwi", 0}, {"nx-panel", 2}, {"native-ufs-root", 1}, {"data-persist", 2},
        {"native-ufs-coherent", 0}, {"dpu-scanout", 0}, {"sheng-video", 0}, {"usb", 0},
        {"platform-sleep", 0}, {"adsp", 0}, {"audio", 0}, {"cam", 0}, {"board-clock", 0}, {"cpufreq", 0}
    };
    for (auto a : args) if (!strcmp(key, a.key)) { *value = a.value; return true; }
    if (scenario == conflictingOwner && (!strcmp(key, "nx-acm") || !strcmp(key, "nx-acm-early"))) {
        *value = 1;
        return true;
    }
    return false;
}
using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static void (*deferred)(void *, wait_result_t);
static void *context;
static unsigned starts, deallocations, sleeps, exits;
static thread_t current_thread() { return &starts; }
static int kernel_thread_start(void (*run)(void *, wait_result_t), void *arg, thread_t *thread) {
    assert(++starts == 1 && !maps && !deferred);
    if (scenario == failedStart) return -1;
    deferred = run;
    context = arg;
    *thread = current_thread();
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t t) { assert(t == current_thread() && ++deallocations == 1); }
static void thread_set_thread_name(thread_t t, const char *) { assert(t == current_thread()); }
static void IOSleep(unsigned ms) { assert(ms == 30000 && ++sleeps == 1 && !maps); }
static void thread_terminate(thread_t t) { assert(t == current_thread() && ++exits == 1); }
extern "C" void nx729j_begin_acm(uintptr_t) { assert(false); } // no DMA owner in a preflight
#include "UsbWorker.inc"

static void checkPreflight() {
    // Supply a valid, aligned mapping with available locks, not a null base
    // which would also skip the normal scan.
    nx729j_scan_usb_smmu(uintptr_t(smmu));
    nx729j_scan_usb_smmu(uintptr_t(smmu));
    assert(nxUsbSelection().state == -1 && !acquired && !dropped);
    assert(starts == 1 && !maps && !releases && !sleeps && !exits);
    if (scenario == failedStart) {
        assert(!deferred && !deallocations);
    } else {
        assert(deferred == nx729j_usb_preflight_late && !context && deallocations == 1);
        deferred(context, 0);
        assert(sleeps == 1 && exits == 1);
    }
    if (scenario == preflight) {
        assert(maps == 3 && releases == 3 && nx_usb_handoff[0] == Halted);
        assert(nx_usb_handoff[5] == 0x33310000 && nx_usb_handoff[10] == 0x210005);
        nxObserveUsb(true); // a later request must not upgrade to Wire
        assert(maps == 3 && releases == 3);
    } else {
        assert(!maps && !releases);
        for (auto field : nx_usb_handoff) assert(!field);
    }
    for (auto field : nx_usb_wire) assert(!field);
    assert(!acquired && !dropped);
}

static void worker() {
    for (const auto &x : clocks) {
        if (x.pa < kGcc + sizeof gcc) gcc[(x.pa - kGcc) / 4] = x.value;
        else refs[(x.pa - 0x1fd4000) / 4] = x.value;
    }
    for (const auto &x : controller) dwc[(x.pa - 0xa60c000) / 4] = x.value;
    if (scenario >= preflight) { checkPreflight(); return; }
    if (scenario == 4) gcc[0x39068 / 4] = 0;
    if (scenario == 5) refs[0x1118 / 4] = 0;
    if (scenario == 6) dwc[0x704 / 4] = 0x80000000;
    if (scenario >= 7) {
        dwc[0x120 / 4] = scenario == 10 ? 0x33310000 : 0x33313130;
        dwc[0x140 / 4] = 0x4020400a;
        dwc[0x14c / 4] = 0x10420086;
        dwc[0x70c / 4] = scenario == 8 ? 0x400000 : 0xd2b8b4;
        dwc[0x704 / 4] = scenario == 17 ? 0x80000000 : 0xf00000;
        dwc[0x118 / 4] = scenario == 9;
        for (unsigned i = 1; i < 9; ++i) dwc[fifoRegs[i] / 4] = i;
        for (unsigned i = 0; i < 3; ++i) scratch[glueRegs[i] / 4] = i + 9;
        if (scenario == 13) sm8550_apps_smmu_lock = nullptr;
        if (scenario == 15) sm8550_apps_smmu_unlock = nullptr;
        smmu[0] = 0x400; smmu[8] = 0x48000008; smmu[9] = 4; smmu[10] = 0x1022;
        if (scenario == 16) smmu[0x800 / 4] = 0x80000040;
        assert(nxUsbSelection().state == -1);
        if (scenario != 12) {
            nx729j_scan_usb_smmu(uintptr_t(smmu));
            assert(deferred == nx729j_acm_late && context == smmu && starts == 1 && deallocations == 1);
            smmu[0x800 / 4] ^= 0x80000040; // never publish later changes
            nx729j_scan_usb_smmu(uintptr_t(smmu));
        }
        nxObserveUsb(true);
        nxObserveUsb(false);
        const int result[] = {2,-3,-3,-5,-1,2,2,2,2,2,-2};
        const int sid[] = {2,0,0,0,0,-1,-1,-1,-1,-4,0};
        assert(nx_usb_wire[0] == result[scenario - 7] && nx_usb_wire[13] == sid[scenario - 7]);
        assert(nx_usb_handoff[0] == (scenario == 17 ? Active : Halted));
        const unsigned want = scenario == 8 || scenario == 9 || scenario == 10 || scenario == 17 ? 3 : 4;
        assert(maps == want && releases == want - (scenario == 11));
        assert(dropped == (scenario < 12 || scenario > 15) && acquired == dropped + (scenario == 14));
        if (scenario == 7) {
            const int32_t fields[] = {2,0,1,2,3,4,9,10,11,5,6,7,8,2,0x400,0x48000008,4,0x1022,0,1,1,0,0};
            for (unsigned i = 0; i < 23; ++i) assert(nx_usb_wire[i] == fields[i]);
        }
        return;
    }
    nxObserveUsb(false);
    nxObserveUsb(true); // latched once, including failures
    assert(!nx_usb_wire[0]);
    if (scenario >= 1 && scenario <= 3) {
        assert(nx_usb_handoff[0] == ReadFailed && maps == scenario && releases == maps - 1);
    } else if (scenario == 4 || scenario == 5) {
        assert(nx_usb_handoff[0] == ClocksUnavailable && maps == scenario - 3 && releases == maps);
        assert(!nx_usb_handoff[5]); // no access to GSNPSID
    } else {
        assert(maps == 3 && releases == 3);
        assert(nx_usb_handoff[0] == (scenario == 6 ? Active : Halted));
        const uint32_t expected[] = {0xa00, 0, 7, 3, 0x33310000, 0x2000, 0x408002,
                                     scenario == 6 ? 0x80000000u : 0u, 0x400000, 0x210005};
        for (unsigned i = 0; i < 10; ++i) assert(uint32_t(nx_usb_handoff[i + 1]) == expected[i]);
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    for (const char *p = argv[1]; *p; ++p) scenario = scenario * 10 + *p - '0';
    worker();
    if (scenario == 7) {
        unsigned calls = 0, failAt = 0, changeAt = 0;
        const Report known{Halted,0xa00,0,7,3,0x33313130,0x102001,0x4020400a,0xf00000,0xd2b8b4,0x10420086};
        auto read = [&](uint64_t pa, uint32_t &out) {
            assert(!failAt || calls < failAt);
            if (++calls == failAt) return false;
            if (pa >= kGcc && pa < kGcc + sizeof gcc) out = gcc[(pa - kGcc) / 4];
            else if (pa >= 0x1fd4000 && pa < 0x1fd8000) out = refs[(pa - 0x1fd4000) / 4];
            else if (allowed(pa, gluePage, glueRegs)) out = scratch[(pa - gluePage) / 4];
            else {
                bool permitted = allowed(pa, dwcPage, fifoRegs);
                for (auto &x : controller) if (pa == x.pa) permitted = true;
                assert(permitted);
                out = dwc[(pa - dwcPage) / 4];
            }
            if (calls == changeAt) out ^= 4;
            return true;
        };
        dwc[0x110 / 4] = known.ctl;
        assert(inspect(known, read).state == 2);
        unsigned total = calls;
        for (unsigned i = 1; i <= total; ++i) {
            calls = 0; failAt = i;
            assert(inspect(known, read).state == -1 && calls == i);
        }
        failAt = 0;
        for (unsigned i = 1; i <= 12; ++i) {
            calls = 0; changeAt = i + total / 2;
            assert(inspect(known, read).state == -4);
        }
    }
    Trace good{};
    auto r = good.run();
    assert(r.state == Halted && good.regs == 12 && r.cap == 0x210005);
    assert(r.off == 0xa00 && !r.reset && r.pipe == 7 && r.ref == 3);
    assert(r.id == 0x33310000 && r.ctl == 0x2000 && r.hw == 0x408002);
    assert(r.dev == 0 && r.status == 0x400000);
    for (unsigned i = 1; i <= good.calls; ++i) {
        Trace broken{};
        broken.fail = i;
        assert(broken.run().state == ReadFailed && broken.calls == i);
    }
    for (unsigned i = 0; i < n; ++i) {
        const uint64_t addr = clocks[i].pa;
        if (i < 2) {
            for (uint32_t completion = 0; completion <= 3; ++completion)
                if (completion != 2) assert(changed(addr, completion << 15).state == ClocksUnavailable);
        } else if (i < 6) {
            r = changed(addr, 1);
            assert(r.state == ClocksUnavailable && r.reset == (1u << (i - 2)));
        } else if (i < 14) {
            r = changed(addr, 0x80000001);
            assert(r.state == ClocksUnavailable && r.off == (0xa00u | (1u << (i - 6))));
            if (i >= 11) assert(changed(addr, 0).state == ClocksUnavailable);
        } else if (i == 14) {
            assert(changed(addr, 1).state == ClocksUnavailable);
        } else {
            assert(changed(addr, 0).state == ClocksUnavailable);
        }
        assert(changed(addr, UINT32_MAX, n).state == ClocksUnavailable);
    }
    assert(changed(0x139068, 0, 2*n + 6).state == ClocksUnavailable);
    assert(changed(0x139068, 0, 3*n + 12).state == ClocksUnavailable);
    assert(changed(0xa60c120, 0x55330001).state == Halted);
    assert(changed(0xa60c120, 0x33320000).state == Halted);
    assert(changed(0xa60c120, 0).state == UnknownCore);
    assert(changed(0xa60c110, 1u << 12).state == WrongMode); // host
    assert(changed(0xa60c110, 0x2800).state == WrongMode); // global soft reset
    assert(changed(0xa60c140, 0x408001).state == WrongMode);
    assert(changed(0xa60c140, 0x408000).state == Halted); // gadget-only
    assert(changed(0xa60c140, 0x408003).state == WrongMode);
    assert(changed(0xa60c14c, 0).state == UnknownCore);
    assert(changed(0xa60c14c, UINT32_MAX).state == UnknownCore);
    assert(changed(0xa60c704, 1u << 30).state == WrongMode);
    assert(changed(0xa60c704, 1u << 31).state == Active);
    assert(changed(0xa60c70c, 0).state == Active);
    assert(changed(0xa60c70c, UINT32_MAX).state == UnknownCore);
    assert(changed(0xa60c70c, 0x400008, 2*n + 6).state == Halted); // SOF
    for (const auto &item : controller) {
        const uint32_t delta = item.pa == 0xa60c70c ? 1u << 22 : 1u << 4;
        assert(changed(item.pa, item.value ^ delta, 2*n + 6).state == Unstable);
    }
}
