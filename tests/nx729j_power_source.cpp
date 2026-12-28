// Exercise the actual publication loop with a synthetic clock and powerd sink.
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "NxBatteryState.h"
using nx_battery::Reading;
using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static int ticks, attached, notifications, registrations, withdrawals, releases;
static bool silent, stale, delayed;
static Reading current{};
uint64_t nx_battery_copy(Reading *out) { *out = current; return current.sampledMs; }
void IOSleep(int ms) {
    assert(ms == 1000 && ++ticks <= 120);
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
int kernel_thread_start(void (*run)(void *, int), void *ctx, thread_t *) { run(ctx, 0); return 0; }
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
    bool attach(void *) { assert(ticks == 4); ++attached; return true; }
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
    void terminate() { assert(ticks == (stale ? 9 : 10)); ++withdrawals; }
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
    nx_power_source_start();
    assert(ticks == 10 && attached == 1 && notifications == 3 && registrations == 1);
    assert(withdrawals == 1 && releases == 1);
    ticks = attached = notifications = registrations = withdrawals = releases = 0;
    stale = true;
    nx_power_source_start();
    assert(ticks == 9 && registrations == 1 && notifications == 2 && withdrawals == 1 && releases == 1);
}
