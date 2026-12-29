// Exercise the actual publication loop with a synthetic clock and powerd sink.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include "NxBatteryState.h"
using nx_battery::Reading;
using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static int ticks, attached, notifications, registrations, withdrawals, releases;
static bool silent, stale, delayed;
static int manualState, classes, cancelAt;
static bool failLoad, failThread, loseWhenAttaching;
static uint64_t age;
static Reading current{};
uint64_t nx_battery_copy(Reading *out) { *out = current; return current.sampledMs + age; }
extern "C" int nx_battery_request(int start) { assert(!start); return manualState; }
extern "C" bool nx_register_battery_class() {
    assert(ticks == 4 && ++classes == 1);
    return !failLoad;
}
extern "C" int nx_battery_publish(int);
void IOSleep(int ms) {
    assert(ms == 1000 && ++ticks <= 120);
    if (ticks == cancelAt) {
        assert(nx_battery_publish(-1) == (registrations ? 3 : 2));
        assert(nx_battery_publish(1) == -EALREADY);
        assert(!nx_battery_publish(0) && nx_battery_publish(-1) == 4);
        return;
    }
    if (silent) return;
    if (delayed) {
        // Both calls see fresh samples but the first expires before the second.
        if (ticks == 1) current = {6, 49, 1, 1, 8900000, 38000, 242, 10};
        else if (ticks == 2) current.sampledMs += Reading::maxAgeMs;
        else current = {9};
        return;
    }
    // Unknown status followed by a full sample, repeat, refresh, then power loss.
    switch (ticks) {
        case 1: current = {6, 0, 0, 0, 1000, 0, 0, 0}; break;
        case 2: current = {6, 49, 1, 1, 8900000, 38000, 242, 10}; break;
        case 3: current.phase = 10; break;
        case 4: current = {6, 50, 1, 2, 8890000, -188000, 235, 10010}; break;
        case 5: current.phase = 11; break;
        case 6: current = {6, 51, 1, 1, 8900000, 38000, 244, 20010}; break;
        case 7: current = {6, 51, 0, 1, 8900000, 38000, 244, 30010}; break;
        case 8: current = {6, 51, 0, 0, 8900000, -38000, 244, 40010}; break;
        case 9: current = {6, 51, 0, stale ? 0 : 2, 8900000, -38000, 244, 50010}; break;
        case 10: current = {9}; break;
        default: assert(false);
    }
}
void thread_set_thread_name(thread_t, const char *) {}
thread_t current_thread() { return nullptr; }
int kernel_thread_start(void (*run)(void *, int), void *ctx, thread_t *) {
    if (failThread) return 1;
    run(ctx, 0);
    return 0;
}
void thread_deallocate(thread_t) {}
struct IOService { static void *getPlatform() { return nullptr; } };
struct OSSymbol {
    const char *key;
    static const OSSymbol *withCString(const char *name) { static OSSymbol symbol; symbol.key = name; return &symbol; }
    void release() const {}
};
struct OSNumber {
    unsigned value;
    static OSNumber *withNumber(unsigned long long n, int bits) {
        static OSNumber number;
        assert(bits == 32);
        number.value = unsigned(n);
        return &number;
    }
    void release() {}
};
constexpr bool kOSBooleanTrue = true, kOSBooleanFalse = false;
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define OSTypeAlloc(x) ([]() -> x * { static x service; return &service; }())
struct IOPMPowerSource {
    bool init() { return true; }
    bool attach(void *) {
        assert(ticks == 4); ++attached;
        if (loseWhenAttaching) current = {9};
        return true;
    }
    void setBatteryInstalled(bool v) { assert(v); }
    void setExternalConnected(bool v) { assert(v == (ticks != 9)); }
    void setIsCharging(bool v) { assert(v == (ticks == 6)); }
    void setCurrentCapacity(unsigned v) { assert(v == (ticks == 4 ? 50u : 51u)); }
    void setMaxCapacity(unsigned v) { assert(v == 100); }
    void setTimeRemaining(int v) { assert(v == 0xffff); }
    void setVoltage(unsigned v) { assert(v == (ticks == 4 ? 8890u : 8900u)); }
    void setAmperage(int v) { assert(v == (ticks == 4 ? -188 : ticks == 9 ? -38 : 38)); }
    void setPSProperty(const OSSymbol *key, bool value) {
        if (!strcmp(key->key, "AppleRawExternalConnected")) assert(value == (ticks != 9));
        else assert(!strcmp(key->key, "FullyCharged") && !value);
    }
    void setPSProperty(const OSSymbol *key, OSNumber *n) {
        assert(!strcmp(key->key, "Temperature") && n->value == (ticks == 4 ? 2350u : 2440u));
    }
    void updateStatus() { assert(ticks == 4 || ticks == 6 || ticks == 9); ++notifications; }
    void registerService() { assert(notifications == 1 && ticks == 4); ++registrations; }
    void terminate() {
        assert(ticks == (loseWhenAttaching ? 4 : cancelAt ? cancelAt : stale ? 9 : 10));
        ++withdrawals;
    }
    void release() { ++releases; }
};
#include "NxPowerSource.inc"
int main() {
    silent = true;
    nx_power_source_start();
    assert(ticks == 120 && !attached && !registrations && !notifications);
    ticks = 0; silent = false; delayed = true;
    nx_power_source_start();
    assert(ticks == 3 && !attached && !registrations && !notifications);
    ticks = 0; delayed = false;
    // In the standalone profile, loss during attach must be handled just
    // like the manual online profile, before the first powerd notification.
    loseWhenAttaching = true;
    nx_power_source_start();
    assert(ticks == 4 && attached == 1 && !registrations && !notifications);
    assert(withdrawals == 1 && releases == 1 && !classes);
    ticks = attached = withdrawals = releases = 0;
    loseWhenAttaching = false;
    nx_power_source_start();
    assert(ticks == 10 && attached == 1 && notifications == 3 && registrations == 1);
    assert(withdrawals == 1 && releases == 1);
    ticks = attached = notifications = registrations = withdrawals = releases = 0;
    stale = true;
    nx_power_source_start();
    assert(ticks == 9 && registrations == 1 && notifications == 2 && withdrawals == 1 && releases == 1);
    assert(!classes && nx_battery_publish(-1) == 0);
    current = {6, 49, 1, 1, 8900000, 38000, 242, 50};
    for (int state = 0; state <= 4; ++state) {
        if (state == 3) continue;
        manualState = state;
        assert(nx_battery_publish(-1) == 0 && nx_battery_publish(1) == -EAGAIN);
    }
    manualState = 3;
    for (unsigned phase = 0; phase <= 11; ++phase) {
        if (phase == 6) continue;
        current.phase = phase;
        assert(nx_battery_publish(-1) == 0 && nx_battery_publish(1) == -EAGAIN);
    }
    current.phase = 6; current.usb = 0;
    assert(nx_battery_publish(-1) == 0 && nx_battery_publish(1) == -EAGAIN);
    current.usb = 1; current.ua = -188000;
    assert(nx_battery_publish(-1) == 0 && nx_battery_publish(1) == -EAGAIN);
    current.ua = 38000; age = Reading::maxAgeMs;
    assert(nx_battery_publish(-1) == 0 && nx_battery_publish(1) == -EAGAIN);
    age = 0;
    assert(nx_battery_publish(0) == -EALREADY && nx_battery_publish(2) == -EINVAL);
    assert(nx_battery_publish(-1) == 1 && !classes);
    for (unsigned kind = 0; kind < 6; ++kind) {
        // Each case starts with a fresh boot. No second worker in a session.
        nx_publish::state = 0;
        ticks = attached = notifications = registrations = withdrawals = releases = classes = 0;
        current = {6, 49, 1, 1, 8900000, 38000, 242, 0};
        stale = false;
        failThread = kind == 0;
        failLoad = kind == 1;
        cancelAt = kind == 2 ? 1 : kind == 3 ? 5 : 0;
        loseWhenAttaching = kind == 4;
        assert(nx_battery_publish(1) == (failThread ? -ENOMEM : 0));
        assert(nx_battery_publish(-1) == 5 && nx_battery_publish(1) == -EALREADY);
        assert(classes == int(kind != 0 && kind != 2));
        assert(attached == int(kind >= 3) && withdrawals == attached && releases == attached);
        assert(registrations == int(kind == 3 || kind == 5));
        assert(notifications == (kind == 3 ? 1 : kind == 5 ? 3 : 0));
    }
}
