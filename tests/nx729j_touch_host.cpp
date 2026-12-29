// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the real NxTouch.inc thread synchronously with a scripted SPI device.
// The RPMh request encoder and command database parser are linked unmodified.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../package/TouchBoard.h"
#include "../package/QcomRpmh.h"
#include "../package/NxGoodix.h"
#include "../package/NxTouchMouse.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
enum Scenario { Normal, SilentIRQ, Partial, Occupied, WrongIC, AckError, BadFrames, ScreenOff,
                Multi, BadAfterDown, EmptyAfterDown, AckAfterDown, HidError, LiftError,
                NoLock, NoUnlock, Contended, LegacyWifi, ForeignWait, WrongRoute, BadArm,
                BadFinish, ChangedWait, StuckWait, StaleCompletion, ForeignIrq, MissingDb };
struct Region { uintptr_t va; };
struct Spi { unsigned poll_limit, poll_only; };
struct Session { Region tlmmIrq; Spi spi; uint8_t *tx, *rx; unsigned actualHz; };
static Session session;
static struct State {
    Scenario scenario;
    bool held, triggered, ready, polling;
    unsigned ms, raised, ioOn, voted, sleeps, threads;
    unsigned mode, versions, infos, events, acks, updates, cancels, cancelAt, confirmedReleases;
    unsigned owner, locks, unlocks, writes, clears;
    const char *conflict;
    uint32_t db[0x20000 / 4], tcs[0x1000 / 4];
    uint8_t copy[0x20000], buffers[2064];
} hw;
static constexpr uintptr_t db = 0x81c60000, drv = 0x17a20000, base = drv + 0xd00;
static constexpr uintptr_t irq = 0xf119000, rst = 0xf118000, io = 0xf13b000;
static constexpr uint32_t ch = 2 * 672, rail = 0x46500;
static int native_touch_error;
namespace nxtouch { static bool power(Session &); }
extern "C" { volatile uint32_t native_hid_input_events[8]; }
extern "C" int nx_touch_rsc_status(void);
static int32_t nxRails[6];
static volatile int32_t *nx_wcn_rails;
static bool PE_parse_boot_argn(const char *key, void *out, int bytes) {
    CHECK(bytes == 4);
    unsigned value = 0;
    if (!strcmp(key, "nx-rsc-owner")) {
        if (!hw.owner) return false;
        value = hw.owner;
    } else if (hw.conflict && !strcmp(hw.conflict, key)) {
        value = !strcmp(key, "wifi") ? 2 : !strcmp(key, "nx-touch") ? 0 : 1;
    } else if (!strcmp(key, "nx-touch")) value = hw.mode;
    else if (!strcmp(key, "wifi")) value = 1;
    else if (!strcmp(key, "sheng-video")) {
        if (hw.conflict && !strcmp(hw.conflict, "omit-video")) return false;
    } else return false;
    *static_cast<unsigned *>(out) = value;
    return true;
}
static bool tryLock() {
    CHECK(!hw.held);
    ++hw.locks;
    if (hw.owner == 1) {
        // A competing attempt while the owner is acquiring the APPS lock
        // cannot enter the GPIO or RSC paths or publish a terminal state.
        CHECK(nx_touch_rsc_status() == 1 && !nxtouch::power(session) && nx_touch_rsc_status() == 1);
    }
    if (hw.scenario == Contended) return false;
    hw.held = true;
    return true;
}
static void unlock() {
    CHECK(hw.held && nx_touch_rsc_status() == (hw.owner == 1 ? 1 : 0));
    ++hw.unlocks;
    hw.held = false;
}
static bool (*sm8550_apps_smmu_lock)();
static void (*sm8550_apps_smmu_unlock)();
struct AppsSmmuLock {
    bool held = sm8550_apps_smmu_lock && sm8550_apps_smmu_unlock && sm8550_apps_smmu_lock();
    bool ready() const { return held || !sm8550_apps_smmu_lock; }
    ~AppsSmmuLock() { if (held) sm8550_apps_smmu_unlock(); }
};
static bool mapRegion(uintptr_t address, size_t bytes, Region &r) {
    CHECK((address == db && bytes == 0x20000) || (address == drv && bytes == 0x10000) ||
          ((address == rst || address == io) && bytes == 0x1000));
    if (address == db && hw.scenario == MissingDb) return false;
    r.va = address;
    return true;
}
static uint32_t rd32(uintptr_t va, unsigned off) {
    if (va == db) { CHECK(off < sizeof hw.db); return hw.db[off / 4]; }
    if (va == drv && !off) return 0x30000;
    if (va == irq && off == 4) return hw.scenario == SilentIRQ ? 1 : 0;
    if (va == drv) { CHECK(off >= 0xd00 && hw.owner == 1); va = base; off -= 0xd00; }
    CHECK(va == base && hw.held && off < sizeof hw.tcs);
    return hw.tcs[off / 4];
}
static void wr32(uintptr_t va, unsigned off, uint32_t v) {
    if (va == irq) { CHECK(!off && v == 0xc3); return; }
    if (va == rst) {
        if (!off) CHECK(v == 0x2c3 && !hw.ioOn);
        else if (v == 2) {
            CHECK(off == 4 && hw.ready && hw.ms >= hw.voted + 15);
            hw.raised = hw.ms;
        } else CHECK(off == 4 && v == 0 && !hw.ioOn);
        return;
    }
    if (va == io) {
        if (!off) { CHECK(v == 0x200); hw.ioOn = hw.ms; }
        else CHECK(off == 4 && v == 2);
        return;
    }
    if (va == drv) {
        CHECK(hw.owner == 1 && hw.held && hw.ready && off == 0x1260 && !v);
        CHECK(nx_touch_rsc_status() == 1 && !hw.clears && hw.tcs[(ch + 0x20) / 4] == 7);
        CHECK(!hw.tcs[1] && !hw.tcs[(ch + 0x24) / 4] && !hw.tcs[(ch + 0x2c) / 4]);
        ++hw.clears;
        if (hw.scenario != StuckWait) hw.tcs[(ch + 0x20) / 4] = 0;
        return;
    }
    CHECK(va == base && hw.held && off < sizeof hw.tcs && hw.scenario != Occupied);
    ++hw.writes;
    CHECK(off == 8 || (off >= ch && off < ch + 672)); // no IRQ enable or other TCS
    if (off == 8) { CHECK(v == 4); hw.tcs[1] &= ~v; return; }
    hw.tcs[off / 4] = v;
    if (off == ch + 0x2c && !v) {
        CHECK(hw.triggered);
        hw.ready = true;
        if (hw.scenario == BadFinish) hw.tcs[(ch + 0x38) / 4] ^= 16;
        if (hw.scenario == ChangedWait) hw.tcs[(ch + 0x20) / 4] = 3;
    }
    if (off == ch + 0x24 && v == 0x10000 && hw.scenario == BadArm)
        hw.tcs[(ch + 0x34) / 4] ^= 1;
    if (off != ch + 0x24 || !(v & (1u << 24))) return;
    CHECK(!hw.triggered && hw.ioOn && hw.ms >= hw.ioOn + 3);
    hw.triggered = true;
    hw.voted = hw.ms;
    CHECK(hw.tcs[(ch + 0x2c) / 4] == 7 && hw.tcs[(ch + 0x20) / 4] == 7);
    const uint32_t regs[] = {rail + 8, rail, rail + 4}, values[] = {7, 3200, 1};
    for (unsigned i = 0; i < 3; ++i) {
        unsigned index = (ch + 0x34 + i * 24) / 4;
        CHECK(hw.tcs[index] == 0x10108 && hw.tcs[index + 1] == regs[i] && hw.tcs[index + 2] == values[i]);
        if (hw.scenario != Partial || i != 2) hw.tcs[index + 3] = 1u << 16;
    }
    if (hw.scenario != SilentIRQ && hw.scenario != Partial && hw.scenario != StaleCompletion) hw.tcs[1] |= 4;
    if (hw.scenario == ForeignIrq) hw.tcs[1] |= 2;
}

#define IOMallocType(T) (&session)
#define bzero(p,n) memset((p),0,(n))
static void *IOMallocData(size_t n) {
    if (n == sizeof hw.copy) return hw.copy;
    CHECK(n == sizeof hw.buffers);
    return hw.buffers;
}
static void IOFreeData(void *p, size_t n) { CHECK(p == hw.copy && n == sizeof hw.copy); }
static void IOSleep(unsigned ms) { hw.ms += ms; CHECK(++hw.sleeps < 500); }
static void IODelay(unsigned) {}
static void IOLog(const char *, ...) {}
static bool snapshot(Session &s) { s.tlmmIrq.va = irq; return true; }
static bool enable(Session &) { return true; }
static bool openBus(Session &s, unsigned hz) {
    hw.polling = s.spi.poll_only == 1;
    return hz == 1000000;
}
static bool configureClock(Session &s, unsigned hz) { s.actualHz = hz; return true; }
static bool touchResting() { return hw.scenario == ScreenOff; }
using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static thread_t current_thread() { return &hw; }
static void thread_set_thread_name(thread_t, const char *) {}
static void thread_deallocate(thread_t) {}
static int kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *thread) {
    CHECK(reinterpret_cast<uintptr_t>(arg) == hw.mode);
    ++hw.threads;
    *thread = current_thread();
    fn(arg, 0);
    return KERN_SUCCESS;
}
static void seal(uint8_t *p, unsigned n) {
    unsigned sum = 0;
    for (unsigned i = 0; i < n - 2; ++i) sum += p[i];
    p[n - 2] = uint8_t(sum); p[n - 1] = uint8_t(sum >> 8);
}
static int geni_spi_transfer(Spi *, const uint8_t *tx, uint8_t *rx, size_t len, int keep) {
    CHECK(hw.raised && hw.ms >= hw.raised + 100 && !keep && len <= 1032);
    if (!rx) {
        const uint8_t ack[] = {0xf0,0,1,3,8,0};
        CHECK(len == 6 && !memcmp(tx, ack, 6) && hw.events > hw.acks);
        ++hw.acks;
        return hw.scenario == AckError || (hw.scenario == AckAfterDown && hw.acks == 2) ? -1 : 0;
    }
    CHECK(len >= 10 && tx[0] == 0xf1 && !tx[1] && tx[2] == 1);
    CHECK(tx[5] == 255 && tx[6] == 255 && tx[7] == 255);
    memset(rx, 0, len);
    uint8_t *p = rx + 8;
    unsigned reg = unsigned(tx[3]) * 256 + tx[4];
    if (reg == 0x14) {
        CHECK(len == 36 && !hw.infos);
        if (++hw.versions == 1) return 0; // controller not ready on first read
        memcpy(p + 10, "9916R", 5);
        seal(p, 28);
    } else if (reg == 0x70) {
        CHECK(hw.versions == 2 && len == (++hw.infos == 1 ? 10u : 161u));
        p[0] = 153;
        if (hw.infos == 1) return 0;
        uint8_t *m = p + 37;  // zero-length frequency lists
        m[0] = 0x80; m[1] = 1; m[2] = 1; m[4] = 16;
        m[44] = hw.scenario == WrongIC ? 9 : 8; m[45] = 3; m[46] = 1;
        m[48] = m[50] = 8;
        seal(p, 153);
    } else {
        CHECK(reg == 0x308 && hw.infos == 2 && len == 98);
        ++hw.events;
        if (hw.scenario == EmptyAfterDown && hw.events > 1)
            return hw.events <= 33 ? 0 : -1; // 32 missed updates after a contact
        if (hw.scenario == HidError && hw.events > 1) return -1;
        if (hw.scenario != BadFrames && hw.events > 2) return -1; // end scripted input
        p[0] = 0x80;
        p[2] = hw.events == 1 ? (hw.scenario == Multi ? 2 : 1) : 0;
        seal(p, 8);
        p[8] = 0x40; p[10] = 0xc0; p[11] = 0x45; p[13] = 0x9b;
        if (p[2] == 2) {
            p[16] = 0x90; p[18] = 123; p[20] = 99;
            seal(p + 8, 18);
        } else if (p[2]) seal(p + 8, 10);
        if (hw.scenario == BadFrames || (hw.scenario == BadAfterDown && hw.events == 2)) p[6] ^= 1;
    }
    return 0;
}
extern "C" int nx_touch_mouse_update(unsigned count, int x, int y, unsigned id) {
    CHECK(hw.mode == 1 && hw.acks == hw.updates + 1);
    if (!hw.updates) CHECK(count == 1 && x == 17855 && y == 39679 && id == 4);
    else CHECK(count == 0);
    ++hw.updates;
    ++native_hid_input_events[6];
    return hw.scenario == HidError ? -33 : 0;
}
extern "C" unsigned nx_screen_stage() {
    CHECK(hw.mode == 2);
    return hw.events ? 11 : 10;
}
extern "C" int nx_screen_update(const nxgoodix::Point *points, unsigned count) {
    CHECK(hw.mode == 2 && hw.acks == hw.updates + 1);
    if (!hw.updates) {
        CHECK(points && count == (hw.scenario == Multi ? 2u : 1u));
        CHECK(points[0].id == 4 && points[0].x == 17856 && points[0].y == 39680);
        if (count > 1) CHECK(points[1].id == 9 && points[1].x == 123 && points[1].y == 99);
    } else CHECK(!points && !count);
    ++hw.updates;
    ++native_hid_input_events[6];
    return hw.scenario == HidError || (hw.scenario == LiftError && !count) ? -33 : 0;
}
static void cancel(unsigned mode) {
    CHECK(hw.mode == mode);
    if (!hw.cancels++) hw.cancelAt = hw.events;
}
extern "C" void nx_touch_mouse_cancel() { cancel(1); }
extern "C" void nx_screen_cancel() { cancel(2); }
extern "C" void nx_screen_rest_release() {
    CHECK(hw.mode == 2 && (hw.scenario == ScreenOff || hw.scenario == LiftError) &&
          hw.events == 2 && hw.acks == 2);
    ++hw.confirmedReleases;
}

#include "../package/NxTouch.inc"

static void runCase(Scenario scenario, unsigned mode = 1, int hid = 0,
                    unsigned owner = 0, const char *conflict = nullptr) {
    memset(&hw, 0, sizeof hw);
    hw.scenario = scenario;
    hw.mode = mode;
    hw.owner = owner;
    hw.conflict = conflict;
    nxtouch::rscState = 0; // a fresh simulated boot
    nxtouch::supplyReady = 0;
    CHECK(!nx_touch_supply_ready());
    nx_wcn_rails = scenario == LegacyWifi ? nullptr : nxRails;
    sm8550_apps_smmu_lock = scenario == NoLock ? nullptr : tryLock;
    sm8550_apps_smmu_unlock = scenario == NoUnlock ? nullptr : unlock;
    hw.db[1] = QCOM_CMD_DB_MAGIC;
    hw.db[2] = 4; hw.db[3] = 1u << 16;
    memcpy(hw.db + 36, "ldob14", 6); hw.db[40] = rail;
    if (scenario == WrongRoute) hw.db[2] = 3;
    hw.tcs[(ch + 0x28) / 4] = 1;
    hw.tcs[0x28 / 4] = hw.tcs[(672 + 0x28) / 4] = 1;
    if (scenario == ForeignWait) hw.tcs[(ch + 0x20) / 4] = 7;
    if (scenario == StaleCompletion) hw.tcs[(ch + 0x40) / 4] = 1u << 16;
    if (scenario == Occupied) hw.tcs[(ch + 0x2c) / 4] = 7;
    for (auto &v : nx_touch_stats) v = 0;
    nx_touch_begin(hid, mode);
    nx_touch_begin(0, mode);
    CHECK(!hw.held && hw.threads == (!hid && (mode == 1 || mode == 2) ? 1u : 0u));
    if (owner != 1) CHECK(!hw.clears && !nx_touch_rsc_status());
}
static void ownerCases() {
    const char *conflicts[] = {"adsp", "audio", "cpufreq", "keyboard", "fingerprint", "cam", "usb",
                               "bluetooth", "platform-sleep", "wifi", "nx-touch", "sheng-video", "omit-video"};
    for (const char *arg : conflicts) {
        runCase(Normal, 2, 0, 1, arg);
        CHECK(nx_touch_rsc_status() == -1 && !hw.ioOn && !hw.writes && !hw.clears);
    }
    struct Expected { Scenario scenario; int status; };
    const Expected cases[] = {{LegacyWifi,-1}, {MissingDb,-2}, {NoLock,-3}, {NoUnlock,-3}, {Contended,-3},
        {WrongRoute,-4}, {Occupied,-5}, {ForeignWait,-5}, {BadArm,-6}, {Partial,-7}, {StaleCompletion,-7},
        {ForeignIrq,-7}, {BadFinish,-8}, {ChangedWait,-8}, {StuckWait,-8}, {SilentIRQ,2}, {Normal,2}};
    for (const auto &c : cases) {
        runCase(c.scenario, 2, 0, 1);
        CHECK(nx_touch_rsc_status() == c.status);
        CHECK(hw.locks == hw.unlocks + (c.scenario == Contended ? 1 : 0));
        CHECK(hw.clears == (c.status == 2 || c.scenario == StuckWait ? 1u : 0u));
        if (c.status == 2) {
            CHECK(hw.writes == 18 && hw.raised && hw.acks == 2 && hw.updates == 2);
            CHECK(!hw.tcs[(ch + 0x20) / 4]);
        } else {
            CHECK(!hw.raised && !hw.updates);
            if (c.status >= -5) CHECK(!hw.writes);
            if (c.status >= -6) CHECK(!hw.triggered);
            if (c.status == -7) CHECK(hw.triggered && !hw.ready);
        }
        if (c.scenario == ForeignIrq) CHECK(hw.tcs[1] == 6);
        if (c.scenario == ForeignWait) CHECK(hw.tcs[(ch + 0x20) / 4] == 7);
        if (c.scenario == ChangedWait) CHECK(hw.tcs[(ch + 0x20) / 4] == 3);
        const unsigned writes = hw.writes;
        CHECK(!nxtouch::power(session) && hw.writes == writes && nx_touch_rsc_status() == c.status);
    }
    runCase(SilentIRQ, 1, 0, 1);
    CHECK(hw.updates == 2 && hw.clears && nx_touch_rsc_status() == 2);
    runCase(Normal, 2, 0, 2);
    CHECK(hw.updates == 2 && hw.writes == 18 && hw.tcs[(ch + 0x20) / 4] == 7);
}
int main() {
    ownerCases();
    runCase(Normal, 0);
    CHECK(!hw.ioOn && !nx_touch_stats[0]);
    runCase(Normal, 3);
    CHECK(!hw.ioOn && !nx_touch_stats[0]);
    runCase(Occupied);
    CHECK(!hw.triggered && !hw.raised && !hw.versions);
    runCase(Partial);
    CHECK(hw.triggered && !hw.ready && !hw.raised && !hw.versions);
    CHECK(!nx_touch_supply_ready());
    runCase(WrongIC);
    CHECK(hw.infos == 2 && !hw.events && !hw.acks && !hw.updates);
    CHECK(!nx_touch_supply_ready());
    for (unsigned mode = 1; mode <= 2; ++mode) {
        runCase(Normal, mode, -5);
        CHECK(!hw.ioOn && !hw.triggered);
        runCase(AckError, mode);
        CHECK(hw.acks == 1 && !hw.updates && hw.cancels);
        runCase(BadFrames, mode);
        CHECK(hw.acks == 16 && !hw.updates && hw.cancels && nx_touch_stats[4] == 16);
        runCase(ScreenOff, mode);
        CHECK(hw.acks == 2 && !hw.updates && hw.cancelAt == 1);
        CHECK(hw.confirmedReleases == (mode == 2 ? 1u : 0u));
        runCase(Normal, mode);
        CHECK(nx_touch_supply_ready());
        CHECK(nx_touch_stats[0] == (mode == 2 ? 11u : 9u));
        CHECK(hw.acks == 2 && hw.updates == 2 && hw.cancelAt == 3 && nx_touch_stats[6] == 2);
        CHECK(hw.polling);
        runCase(SilentIRQ, mode);
        CHECK(hw.ready && hw.acks == 2 && hw.updates == 2);
        runCase(BadAfterDown, mode);
        CHECK(hw.updates == 1 && hw.cancelAt == 2 && nx_touch_stats[4] == 1);
        runCase(EmptyAfterDown, mode);
        CHECK(hw.updates == 1 && hw.acks == 1 && hw.cancelAt == 33);
        runCase(AckAfterDown, mode);
        CHECK(hw.updates == 1 && hw.cancelAt == 2 && int32_t(nx_touch_stats[1]) == -61);
        runCase(HidError, mode);
        CHECK(hw.updates == 1 && hw.cancelAt == 1 && int32_t(nx_touch_stats[2]) == -33 && !nx_touch_stats[6]);
    }
    runCase(LiftError, 2);
    CHECK(hw.updates == 2 && hw.confirmedReleases == 1 && hw.cancelAt == 3 &&
          int32_t(nx_touch_stats[2]) == -33 && nx_touch_stats[6] == 1);
    runCase(Multi, 2);
    CHECK(hw.acks == 2 && hw.updates == 2 && nx_touch_stats[5] == 1 && nx_touch_stats[6] == 2);
    return 0;
}
