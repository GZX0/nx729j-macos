// SPDX-License-Identifier: BSD-2-Clause-Patent
// The production devfs, foreground grant and poll loop share one lock.
#include <assert.h>
#include <stdint.h>
#include <string.h>

enum Kind { Boolean, Number, Data, Dict, Array };
struct OSObject {
    Kind kind;
    unsigned refs = 0;
    void release() { assert(refs); --refs; }
};
static OSObject yes{Boolean}, no{Boolean};
static OSObject *const kOSBooleanTrue = &yes, *const kOSBooleanFalse = &no;
struct OSNumber : OSObject {
    static constexpr Kind type = Number;
    uint64_t n;
    uint64_t unsigned64BitValue() const { return n; }
    uint32_t unsigned32BitValue() const { return uint32_t(n); }
};
struct OSData : OSObject {
    static constexpr Kind type = Data;
    int32_t seed;
    unsigned length;
    unsigned getLength() const { return length; }
    const void *getBytesNoCopy() const { return &seed; }
};
enum Key {
    kIOConsoleSessionOnConsoleKey, kIOConsoleSessionUIDKey, kIOConsoleSessionAuditIDKey,
    kIOConsoleSessionScreenIsLockedKey, kIOConsoleSessionLoginDoneKey,
    kIOConsoleUsersSeedKey, kIOConsoleUsersKey, kIOConsoleLockedKey
};
struct OSDictionary : OSObject {
    static constexpr Kind type = Dict;
    OSObject *fields[5];
    OSObject *getObject(Key k) const { return fields[k]; }
};
struct OSArray : OSObject {
    static constexpr Kind type = Array;
    unsigned n;
    OSObject *entries[2];
    unsigned getCount() const { return n; }
    OSObject *getObject(unsigned i) const { assert(i < 2); return entries[i]; }
};
template<class T> static T *cast(OSObject *obj) {
    return obj && obj->kind == T::type ? static_cast<T *>(obj) : nullptr;
}
#define OSDynamicCast(T, p) cast<T>(p)
static OSNumber uid{{Number}, 501}, audit{{Number}, 28};
static OSData epoch{{Data}, 1, 4};
static OSDictionary console{{Dict}, {&yes, &uid, &audit, nullptr, &yes}};
static OSArray sessions{{Array}, 1, {&console, &console}};
static OSObject *props[3]{&epoch, &sessions, &no};
static bool changeDuringRead, missingResources, missingRoot;
struct IORegistryEntry {
    static IORegistryEntry *getRegistryRoot();
    OSObject *copyProperty(Key k);
};
struct IOService : IORegistryEntry {
    static IOService *getResourceService();
};
static IORegistryEntry root;
static IOService resources;
IORegistryEntry *IORegistryEntry::getRegistryRoot() { return missingRoot ? nullptr : &root; }
IOService *IOService::getResourceService() { return missingResources ? nullptr : &resources; }
struct audit_token_t { uint32_t val[8]; };
static audit_token_t token{{501, 501, 20, 501, 20, 1, 28, 3}};
static int current_task() { return 1; }
static void task_get_audit_token(int task, audit_token_t *t) { assert(task); *t = token; }

#define NX_USB_WORKER_HOST_TEST 1
#include "nx729j_usb_node.cpp"
OSObject *IORegistryEntry::copyProperty(Key k) {
    assert(!lock.held && (k == kIOConsoleUsersSeedKey ? this == &resources : this == &root));
    if (changeDuringRead && k == kIOConsoleLockedKey) ++epoch.seed;
    auto *obj = props[k - kIOConsoleUsersSeedKey];
    if (obj) ++obj->refs;
    return obj;
}

static bool noMemory;
static unsigned kicks, waits;
static void (*action)();
static IOLock *IOLockAlloc() { return noMemory ? nullptr : &lock; }
constexpr unsigned kMillisecondScale = 1000000, THREAD_UNINT = 0;
static void clock_interval_to_deadline(unsigned n, unsigned scale, uint64_t *out) {
    assert(n == 1 && scale == kMillisecondScale); *out = waits + 1;
}
static void IOLockWakeup(IOLock *l, void *ctx, bool one) {
    assert(l->held && ctx && one); ++kicks;
}
static void IOLockSleepDeadline(IOLock *l, void *ctx, uint64_t when, unsigned mode) {
    assert(ctx && ++waits == when && waits < 500 && mode == THREAD_UNINT);
    IOLockUnlock(l);
    action();
    IOLockLock(l);
}
namespace nx_usb {
enum class Phase { Fresh, Online, Retained, Stopped };
template<class Bus> struct Owner {
    Acm channel;
    Phase state = Phase::Online;
    unsigned polls = 0, stops = 0;
    bool fail = false, alreadyHalted = false;
    Acm &pipe() { return channel; }
    Phase phase() const { return state; }
    bool poll() {
        assert(lock.held && state == Phase::Online);
        ++polls;
        if (fail) {
            if (alreadyHalted) halt();
            else state = Phase::Retained;
            return false;
        }
        if (polls == 1) channel.lineState(0, 1);
        return true;
    }
    bool halt() {
        assert(!stops++);
        channel.stop();
        state = Phase::Stopped;
        return true;
    }
};
}
#include "NxUsbWorker.h"

static nx_usb::Owner<int> device;
static int openFd() { return driver->open(dev, FREAD | FWRITE | O_NONBLOCK, 0, nullptr); }
static void cycle() {
    IOLockLock(&lock);
    device.pipe().lineState(0, 0);
    device.pipe().lineState(0, 1);
    nx_usb::nodeChangedLocked();
    IOLockUnlock(&lock);
}
static void balanced() {
    assert(!epoch.refs && !yes.refs && !no.refs && !sessions.refs && !lock.held);
}
static void credentials() {
    for (int i = 0; i < 16; ++i) {
        switch (i) {
            case 0: props[0] = nullptr; break;
            case 1: props[0] = &yes; break;
            case 2: epoch.length = 1; break;
            case 3: epoch.seed = 0; break;
            case 4: props[1] = nullptr; break;
            case 5: props[2] = &yes; break;
            case 6: props[2] = nullptr; break;
            case 7: sessions.n = 2; break;
            case 8: uid.n += 1ULL << 32; break;
            case 9: audit.n = 0; break;
            case 10: console.fields[kIOConsoleSessionOnConsoleKey] = &no; break;
            case 11: console.fields[kIOConsoleSessionLoginDoneKey] = nullptr; break;
            case 12: console.fields[kIOConsoleSessionScreenIsLockedKey] = &yes; break;
            case 13: changeDuringRead = true; break;
            case 14: missingResources = true; break;
            case 15: missingRoot = true; break;
        }
        assert(!nx_usb::consoleUser(501).current());
        balanced();
        props[0] = &epoch; props[1] = &sessions; props[2] = &no;
        epoch.length = 4; epoch.seed = 1; sessions.n = 1;
        uid.n = 501; audit.n = 28;
        console.fields[0] = console.fields[4] = &yes;
        console.fields[3] = nullptr; changeDuringRead = false;
        missingRoot = missingResources = false;
    }
    auto grant = nx_usb::consoleUser(501);
    assert(grant.current() && grant.caller(501) && !grant.caller(502));
    ++epoch.seed;
    assert(!grant.current() && !grant.caller(501));
    grant.release();
    balanced();
}
static void login() {
    if (waits < 51) {
        assert(!driver);
        if (waits == 5) { props[2] = &no; ++epoch.seed; }
        return;
    }
    assert(driver && openFd() == EWOULDBLOCK); // pre-login DTR was discarded
    cycle();
    ++token.val[6];
    assert(openFd() == EACCES);
    --token.val[6];
    token.val[3] = 0;
    assert(openFd() == EACCES);
    token.val[3] = 501;
    assert(!openFd() && kicks == 1);
    uint8_t b = 47;
    uio tx{&b, 1, 1};
    assert(!driver->write(dev, &tx, 0) && !tx.remaining);
    assert(!driver->select(dev, FREAD, &dev, nullptr));
    // Both changes take place between polls. The old generation is
    // revoked synchronously in the fd path before the worker wakes.
    epoch.seed += 2;
    tx = {&b, 1, 1};
    assert(driver->write(dev, &tx, 0) == EACCES && tx.remaining == 1);
}
static void error() { device.fail = true; }
static void switched() {
    if (waits == 1) {
        assert(driver);
        uid.n = 502;
        ++epoch.seed;
        assert(openFd() == EACCES);
    } else if (waits == 5) {
        uid.n = 501;
        ++epoch.seed;
    } else if (waits == 51) {
        cycle();
        assert(!openFd());
        props[2] = &yes;
        ++epoch.seed;
    }
}
int main(int argc, char **argv) {
    assert(argc == 2);
    credentials();
    const char *mode = argv[1];
    uint32_t user = 501;
    int expected = EIO;
    action = error;
    if (!strcmp(mode, "login")) { props[2] = &yes; expected = EACCES; action = login; }
    else if (!strcmp(mode, "switch")) { expected = EACCES; action = switched; }
    else if (!strcmp(mode, "uid")) { user = 502; expected = EINVAL; }
    else if (!strcmp(mode, "memory")) { noMemory = true; expected = ENOMEM; }
    else if (!strcmp(mode, "publish")) { failNode = true; expected = ENXIO; }
    else if (!strcmp(mode, "halted")) device.alreadyHalted = true;
    else assert(!strcmp(mode, "fault"));
    nx_usb::Worker<int> worker(device, user);
    assert(worker.run() == expected && worker.run() == EBUSY);
    assert(device.stops == 1 && device.phase() == nx_usb::Phase::Stopped);
    if (action == login) assert(waits == 51 && device.polls == 51 && signals == 1);
    if (driver) assert(openFd() == ENXIO);
    else assert(!device.polls);
    balanced();
}
