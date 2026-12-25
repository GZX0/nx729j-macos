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
                Multi, BadAfterDown, EmptyAfterDown, AckAfterDown, HidError };
struct Region { uintptr_t va; };
struct Spi { unsigned poll_limit, poll_only; };
struct Session { Region tlmmIrq; Spi spi; uint8_t *tx, *rx; unsigned actualHz; };
static Session session;
static struct State {
    Scenario scenario;
    bool held, triggered, ready, polling;
    unsigned ms, raised, ioOn, voted, sleeps, threads;
    unsigned mode, versions, infos, events, acks, updates, cancels, cancelAt;
    uint32_t db[0x20000 / 4], tcs[0x1000 / 4];
    uint8_t copy[0x20000], buffers[2064];
} hw;
static constexpr uintptr_t db = 0x81c60000, drv = 0x17a20000, base = drv + 0xd00;
static constexpr uintptr_t irq = 0xf119000, rst = 0xf118000, io = 0xf13b000;
static constexpr uint32_t ch = 2 * 672, rail = 0x16500;
static int native_touch_error;
extern "C" { volatile uint32_t native_hid_input_events[8]; }
struct AppsSmmuLock {
    AppsSmmuLock() { CHECK(!hw.held); hw.held = true; }
    bool ready() const { return hw.held; }
    ~AppsSmmuLock() { hw.held = false; }
};
static bool mapRegion(uintptr_t address, size_t bytes, Region &r) {
    CHECK((address == db && bytes == 0x20000) || (address == drv && bytes == 0x10000) ||
          ((address == rst || address == io) && bytes == 0x1000));
    r.va = address;
    return true;
}
static uint32_t rd32(uintptr_t va, unsigned off) {
    if (va == db) { CHECK(off < sizeof hw.db); return hw.db[off / 4]; }
    if (va == drv && !off) return 0x30000;
    if (va == irq && off == 4) return hw.scenario == SilentIRQ ? 1 : 0;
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
    CHECK(va == base && hw.held && off < sizeof hw.tcs && hw.scenario != Occupied);
    CHECK(off == 8 || (off >= ch && off < ch + 672)); // no IRQ enable or other TCS
    if (off == 8) { CHECK(v == 4); hw.tcs[1] &= ~v; return; }
    hw.tcs[off / 4] = v;
    if (off == ch + 0x2c && !v) { CHECK(hw.triggered); hw.ready = true; }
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
    if (hw.scenario != SilentIRQ && hw.scenario != Partial) hw.tcs[1] |= 4;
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
    return hw.scenario == HidError ? -33 : 0;
}
static void cancel(unsigned mode) {
    CHECK(hw.mode == mode);
    if (!hw.cancels++) hw.cancelAt = hw.events;
}
extern "C" void nx_touch_mouse_cancel() { cancel(1); }
extern "C" void nx_screen_cancel() { cancel(2); }

#include "../package/NxTouch.inc"

static void runCase(Scenario scenario, unsigned mode = 1, int hid = 0) {
    memset(&hw, 0, sizeof hw);
    hw.scenario = scenario;
    hw.mode = mode;
    hw.db[1] = QCOM_CMD_DB_MAGIC;
    hw.db[2] = 1; hw.db[3] = 1u << 16;
    memcpy(hw.db + 36, "ldob14", 6); hw.db[40] = rail;
    hw.tcs[(ch + 0x28) / 4] = 1;
    if (scenario == Occupied) hw.tcs[(ch + 0x2c) / 4] = 7;
    for (auto &v : nx_touch_stats) v = 0;
    nx_touch_begin(hid, mode);
    nx_touch_begin(0, mode);
    CHECK(!hw.held && hw.threads == (!hid && (mode == 1 || mode == 2) ? 1u : 0u));
}
int main() {
    runCase(Normal, 0);
    CHECK(!hw.ioOn && !nx_touch_stats[0]);
    runCase(Normal, 3);
    CHECK(!hw.ioOn && !nx_touch_stats[0]);
    runCase(Occupied);
    CHECK(!hw.triggered && !hw.raised && !hw.versions);
    runCase(Partial);
    CHECK(hw.triggered && !hw.ready && !hw.raised && !hw.versions);
    runCase(WrongIC);
    CHECK(hw.infos == 2 && !hw.events && !hw.acks && !hw.updates);
    for (unsigned mode = 1; mode <= 2; ++mode) {
        runCase(Normal, mode, -5);
        CHECK(!hw.ioOn && !hw.triggered);
        runCase(AckError, mode);
        CHECK(hw.acks == 1 && !hw.updates && hw.cancels);
        runCase(BadFrames, mode);
        CHECK(hw.acks == 16 && !hw.updates && hw.cancels && nx_touch_stats[4] == 16);
        runCase(ScreenOff, mode);
        CHECK(hw.acks == 2 && !hw.updates && hw.cancelAt == 1);
        runCase(Normal, mode);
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
    runCase(Multi, 2);
    CHECK(hw.acks == 2 && hw.updates == 2 && nx_touch_stats[5] == 1 && nx_touch_stats[6] == 2);
    return 0;
}
