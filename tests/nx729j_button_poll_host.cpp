// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real NX poller and br_read8 against a synchronous SPMI model.
#include "../package/BootResetCore.h"
#include <cassert>
#include <cstring>

static constexpr uint64_t kCore = 0xc400000, kCnfg = 0xc42d000, kObsrvr = 0xc440000;
static constexpr unsigned kPonPpid = 0x013, kGpioPpid = 0x18d, kRtSts = 0x10;
static constexpr unsigned kPowerBit = 128, kResinBit = 64, kGpioBit = 1;
static constexpr unsigned kReportPower = 2, kReportVolumeUp = 4, kReportVolumeDown = 8;
static volatile int32_t native_buttons_stats[10];
static br_arbiter gArb;
static int gPon, gGpio;
static uint32_t gApids;
static unsigned buttons, touch, threads, maps, live, failMap, ticks, delivered, terminated;
static bool missing, threadFail, badApid;
static unsigned badMap, badKind;
static uint32_t core[0x3000 / 4], cnfg[0x4000 / 4], obs[0x8000 / 4];
struct Mapping {
    uint64_t size;
    uint64_t getLength() const {return size;}
    void release() { assert(live); --live; }
};
struct Window { Mapping *map; volatile uint32_t *va; };
static Window gCore, gCnfg, gObs;
static Mapping mapping[3];
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)

static bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    ++maps;
    if (maps == 1) { assert(base == kCore && size == sizeof core); w.va = core; }
    else if (maps == 2) { assert(base == kCnfg && size == sizeof cnfg); w.va = cnfg; }
    else { assert(maps == 3 && base == kObsrvr && size == sizeof obs); w.va = obs; }
    if (maps == failMap) { w.va = nullptr; return false; }
    w.map = &mapping[maps-1];
    w.map->size = size;
    if (badMap == maps) {
        if (badKind==0) --w.map->size;
        if (badKind==1) w.va=nullptr;
        if (badKind==2) w.va=reinterpret_cast<uint32_t *>(uintptr_t(w.va)+1u);
        if (badKind==3) w.va=reinterpret_cast<uint32_t *>(UINTPTR_MAX-3u);
    }
    ++live;
    return true;
}
static int findApid(uint32_t ppid) {
    assert(gArb.core == core && gArb.cnfg == cnfg && gArb.ee == 0 && gApids == 1024);
    assert(ppid == kPonPpid || ppid == kGpioPpid);
    return ppid == kPonPpid ? 0 : (missing ? -1 : badApid ? 1024 : 1023);
}
static void fail(int stage, int rc) { native_buttons_stats[0] = -stage; native_buttons_stats[8] = rc; }
static bool PE_parse_boot_argn(const char *arg, unsigned *out, size_t len) {
    assert(len == sizeof(*out));
    if (!std::strcmp(arg, "buttons")) *out = buttons;
    else { assert(!std::strcmp(arg, "nx-touch")); *out = touch; }
    return *out != 0;
}
using thread_t = void *;
using wait_result_t = int;
static constexpr int KERN_SUCCESS = 0;
static thread_t current_thread() { return &mapping; }
static void thread_set_thread_name(thread_t, const char *) {}
static void thread_deallocate(thread_t) {}
static void thread_terminate(thread_t self) { assert(self == current_thread() && !live); ++terminated; }
static int kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *out) {
    ++threads;
    if (threadFail) return -1;
    *out = current_thread();
    fn(arg, 0);
    return KERN_SUCCESS;
}

// The first two samples still hold menu keys. A failed second read must
// invalidate the whole sample. Also model a delayed GPIO completion,
// successful recovery, seven failures and a permanent PON timeout.
struct Reading { unsigned pon, gpio, expected; };
static constexpr Reading samples[] = {
    {128,1,2}, {0,0,4}, {0,1,0}, {128,1,2}, {128,1,2}, {64,1,8},
    {0,0,4}, {192,0,14}, {0,1,0}
};
static constexpr unsigned count = sizeof samples / sizeof samples[0];
static constexpr unsigned second = 1023 * BR_OBS_APID_STRIDE / 4;
static void IOSleep(unsigned ms) {
    assert(ms == 10 && ticks < count + 19 && live == 3);
    const auto sample = ticks < count ? samples[ticks] : Reading{0,1,0};
    std::memset(obs, 0, sizeof obs);
    obs[BR_RDATA0 / 4] = sample.pon;
    obs[second + BR_RDATA0 / 4] = sample.gpio;
    // NACK from GPIO, followed by one valid sample, then PON timeout.
    obs[BR_STATUS / 4] = ticks < count + 11 ? BR_STATUS_DONE : 0;
    obs[second + BR_STATUS / 4] = ticks >= count && ticks < count + 2 ? 0u :
        ticks >= count + 3 && ticks < count + 10 ? 3u : 1u;
    ++ticks;
}
extern "C" int nx_keys_sample(unsigned mask, bool valid) {
    assert(ticks == delivered + 3 && native_buttons_stats[0] == 5);
    ++delivered;
    const unsigned cmd = br_cmd(BR_OP_EXT_READL, 0x10, 0);
    const bool waiting = ticks == count + 2 || ticks > count + 12;
    assert(obs[BR_CMD / 4] == (waiting ? 0 : cmd) && !obs[BR_WDATA0 / 4]);
    assert(obs[second + BR_CMD / 4] == (!waiting && ticks <= count + 11 ? cmd : 0));
    assert(!obs[second + BR_WDATA0 / 4]);
    if (ticks <= count) assert(valid && mask == samples[ticks - 1].expected);
    else assert(valid == (ticks == count + 3 || ticks == count + 11) && mask == 0);
    return 0;
}

#include "../package/NxButtonPoll.inc"

static void reset() {
    assert(!live && !gCore.va && !gCnfg.va && !gObs.va);
    for (auto &s : native_buttons_stats) s = 0;
    threads = maps = failMap = ticks = delivered = terminated = 0;
    missing = threadFail = badApid = false;
    badMap = badKind = 0;
    buttons = touch = 2;
    core[0] = BR_VERSION_V7_MIN;
    core[BR_FEATURES / 4] = 1024;
}
int main() {
    reset();
    assert(!threads && !maps);
    for (buttons = 0; buttons < 4; ++buttons)
        for (touch = 0; touch < 4; ++touch)
            if (buttons != 2 || touch != 2) nx_buttons_begin();
    assert(!threads && !maps);
    reset(); native_buttons_stats[0] = 3; nx_buttons_begin();
    assert(!threads && !maps && native_buttons_stats[0] == 3);
    reset(); threadFail = true; nx_buttons_begin();
    assert(!maps && native_buttons_stats[0] == -10);
    for (unsigned i = 1; i <= 3; ++i) {
        reset(); failMap = i; nx_buttons_begin();
        assert(maps == i && native_buttons_stats[0] == -11 && terminated == 1);
        for (unsigned k = 0; k < 4; ++k) {
            reset(); badMap=i; badKind=k; nx_buttons_begin();
            assert(maps==i && !ticks && !live && native_buttons_stats[0]==-11 && terminated==1);
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        reset();
        if (i < 2) core[0] = i ? BR_VERSION_V8_MIN : BR_VERSION_V7_MIN - 1;
        else core[BR_FEATURES / 4] = i == 2 ? 0 : 1025;
        nx_buttons_begin();
        assert(maps == 1 && !ticks && native_buttons_stats[0] == -12);
    }
    reset(); missing = true; nx_buttons_begin();
    assert(maps == 2 && !ticks && native_buttons_stats[0] == -13);
    reset(); badApid = true; nx_buttons_begin();
    assert(maps == 2 && !ticks && !live && native_buttons_stats[0] == -13);
    reset(); native_buttons_stats[2]=INT32_MAX; native_buttons_stats[6]=-1;
    nx_buttons_begin();
    assert(uint32_t(native_buttons_stats[2])==uint32_t(INT32_MAX)+count && native_buttons_stats[6]==16);
    reset(); nx_buttons_begin(); nx_buttons_begin();
    assert(threads == 1 && terminated == 1 && maps == 3 && !live && ticks == count + 19 && delivered == ticks - 2);
    assert(native_buttons_stats[0] == -14 && native_buttons_stats[2] == int(count));
    assert(native_buttons_stats[4] == 0 && native_buttons_stats[5] == 1023);
    assert(native_buttons_stats[6] == 17 && native_buttons_stats[8] == 1);
    assert(!native_buttons_stats[1] && !native_buttons_stats[7] && !native_buttons_stats[9]);
}
