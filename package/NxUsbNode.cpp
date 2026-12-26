// SPDX-License-Identifier: BSD-2-Clause-Patent
// A single raw byte stream. Each successful open holds one DTR epoch
// until the last close, even if the host disconnects and reconnects.
#include "NxUsbNode.h"
#ifndef NX_USB_NODE_HOST_TEST
#include <IOKit/IOService.h>
#include <IOKit/IOKitKeysPrivate.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/task.h>
#include <sys/param.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/filio.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <libkern/libkern.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <miscfs/devfs/devfs.h>
#ifndef XNU_KERNEL_PRIVATE
// Static kernel link only. XNU 12377.121.6 kern/task.h:1184,
// kern/task.c:7875. Non-blocking token snapshot, not a kext KPI.
extern "C" void task_get_audit_token(task_t, audit_token_t *);
#endif
#endif

namespace nx_usb {
namespace {
struct Lane {
    struct selinfo waiters;
    bool copying, recorded;
};
struct Device {
    NodeBackend io;
    dev_t dev;
    uint64_t epoch;
    unsigned sleepers;
    bool opening, cancelled, disabled;
    Lane input, output;
};
Device node{};
enum { Unused, Publishing, Ready };
int publication;

bool published() { return __atomic_load_n(&publication, __ATOMIC_ACQUIRE) == Ready; }
bool matches(dev_t dev) { return published() && node.dev == dev; }

struct Guard {
    Guard() { IOLockLock(node.io.lock); }
    ~Guard() { IOLockUnlock(node.io.lock); }
};
bool foreground() {
    return node.io.foregroundLocked(node.io.context, node.io.user);
}
bool allowed() {
    return kauth_getuid() == node.io.user && node.io.callerLocked(node.io.context) && foreground();
}
bool live(uint64_t id) {
    return !node.disabled && node.epoch == id && node.io.channel->live(id);
}
int waitLocked() {
    ++node.sleepers;
    const int error = msleep(&node, IOLockGetMachLock(node.io.lock), PZERO | PCATCH, "nx-acm", nullptr);
    --node.sleepers;
    return error;
}
void notifyLocked() {
    if (node.sleepers) wakeup(&node);
    auto notify = [](Lane &lane, unsigned count) {
        if (!lane.recorded || (live(node.epoch) && (lane.copying || !count))) return;
        lane.recorded = false;
        selwakeup(&lane.waiters);
    };
    notify(node.input, node.io.channel->readable(node.epoch));
    notify(node.output, node.io.channel->writable(node.epoch));
}
void kickLocked() { node.io.kickLocked(node.io.context); }

int openNode(dev_t dev, int flags, int, struct proc *) {
    if (!matches(dev)) return ENXIO;
    Guard guard;
    if (node.disabled) return ENXIO;
    if (!allowed() || (flags & (FREAD | FWRITE)) != (FREAD | FWRITE)) return EACCES;
    if (node.opening || node.epoch) return EBUSY;
    node.opening = true;
    node.cancelled = false;
    int error = 0;
    for (;;) {
        if (node.disabled) { error = ENXIO; break; }
        if (node.cancelled || !allowed()) { error = EACCES; break; }
        node.epoch = node.io.channel->acquire();
        if (node.epoch) { kickLocked(); break; }
        if (flags & O_NONBLOCK) { error = EWOULDBLOCK; break; }
        error = waitLocked();
        if (error) break;
    }
    node.opening = false;
    return error;
}

int closeNode(dev_t dev, int, int, struct proc *) {
    if (!matches(dev)) return ENXIO;
    Guard guard;
    // d_close may run on behalf of another process. Always retire the
    // old epoch, without consuming a newer, still-unclaimed assertion.
    if (node.epoch) {
        node.io.channel->close(node.epoch);
        node.epoch = 0;
        notifyLocked();
        kickLocked();
    }
    return 0;
}

unsigned available(bool writing, uint64_t id) {
    return writing ? node.io.channel->writable(id) : node.io.channel->readable(id);
}

// Return at most one short transfer per call. A lane reserves its space
// while the lock is dropped for a faultable copy. No second writer can
// consume that space. Recheck the saved epoch before committing bytes.
int transfer(dev_t dev, struct uio *uio, int flags, bool writing) {
    if (!matches(dev)) return ENXIO;
    if (!uio || !uio_isuserspace(uio)) return EINVAL;
    Guard guard;
    if (!allowed()) return EACCES;
    const uint64_t id = node.epoch;
    if (!id) return EBADF;
    if (!uio_resid(uio)) return 0;
    if (uio_resid(uio) < 0 || !uio_curriovlen(uio)) return EINVAL;
    Lane &lane = writing ? node.output : node.input;
    unsigned n = 0;
    for (;;) {
        if (!live(id)) return writing ? EPIPE : 0;
        if (!allowed()) return EACCES;
        n = available(writing, id);
        if (n && !lane.copying) break;
        if (flags & IO_NDELAY) return EWOULDBLOCK;
        const int error = waitLocked();
        if (error) return error;
    }
    uint8_t bytes[1024];
    if (n > sizeof bytes) n = sizeof bytes;
    if (n > uio_curriovlen(uio)) n = unsigned(uio_curriovlen(uio));
    if (n > uint64_t(uio_resid(uio))) n = unsigned(uio_resid(uio));
    if (!writing && node.io.channel->read(id, bytes, n) != n) return EIO;
    lane.copying = true;
    const auto address = uio_curriovbase(uio);
    IOLockUnlock(node.io.lock);
    int error = writing ? copyin(address, bytes, n) : copyout(bytes, address, n);
    IOLockLock(node.io.lock);
    lane.copying = false;
    if (!live(id)) {
        // Never update the caller's residual count for a discarded copy.
        error = writing ? EPIPE : 0;
    } else {
        if (!allowed()) error = EACCES;
        if (!error && writing && node.io.channel->write(id, bytes, n) != n) error = EIO;
        if (!error) uio_update(uio, n);
        // A fault after a read consumed bytes would corrupt this stream.
        // End it instead of returning a truncated SSH packet on retry.
        else if (!writing || error == EIO) node.io.channel->close(id);
        kickLocked();
    }
    notifyLocked();
    return error;
}

int readNode(dev_t d, struct uio *u, int flags) { return transfer(d, u, flags, false); }
int writeNode(dev_t d, struct uio *u, int flags) { return transfer(d, u, flags, true); }

int ioctlNode(dev_t dev, u_long command, caddr_t arg, int, struct proc *) {
    if (!matches(dev)) return ENXIO;
    Guard guard;
    if (!allowed()) return EACCES;
    if (!node.epoch) return EBADF;
    if (command != FIONBIO && command != FIOASYNC && command != FIONREAD) return ENOTTY;
    if (!arg) return EINVAL;
    int &value = *reinterpret_cast<int *>(arg);
    // XNU F_SETFL sends FIONBIO followed by FIOASYNC. The fileglob
    // supplies IO_NDELAY to each operation. No SIGIO service is offered.
    if (command == FIOASYNC && value) return ENOTTY;
    if (command == FIONREAD) value = int(node.io.channel->readable(node.epoch));
    return 0;
}

int selectNode(dev_t dev, int which, void *wql, struct proc *p) {
    if (which != FREAD && which != FWRITE) return 0;
    if (!matches(dev)) return 1;
    Guard guard;
    if (!allowed() || !live(node.epoch)) return 1; // immediate error or EOF
    const bool writing = which == FWRITE;
    Lane &lane = writing ? node.output : node.input;
    if (!lane.copying && available(writing, node.epoch)) return 1;
    selrecord(p, &lane.waiters, wql);
    lane.recorded = true;
    return 0;
}

// Keep the arm64e function-pointer types exact. The BSD eno_* macros
// cast enodev(void) and enodev_strat(void) to unrelated signatures.
int unsupportedStop(struct tty *, int) { return ENODEV; }
int unsupportedReset(int) { return ENODEV; }
int unsupported() { return ENODEV; }
void unsupportedStrategy(struct buf *) {}
const struct cdevsw operations = {
    openNode, closeNode, readNode, writeNode, ioctlNode, unsupportedStop, unsupportedReset, nullptr,
    selectNode, unsupported, unsupportedStrategy, unsupported, unsupported, 0
};
} // namespace

int publishNode(const NodeBackend &backend) {
    if (!backend.lock || !backend.channel || !backend.user || backend.user == UINT32_MAX ||
        !backend.foregroundLocked || !backend.kickLocked || !backend.callerLocked) return EINVAL;
    int old = Unused;
    if (!__atomic_compare_exchange_n(&publication, &old, Publishing, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return EBUSY;
    const int slot = cdevsw_add(-1, &operations);
    if (slot < 0) {
        __atomic_store_n(&publication, Unused, __ATOMIC_RELEASE);
        return ENXIO;
    }
    const dev_t dev = makedev(slot, 0);
    if (!devfs_make_node(dev, DEVFS_CHAR, backend.user, 0, 0600, "nx729j-acm")) {
        if (cdevsw_remove(slot, &operations) == slot)
            __atomic_store_n(&publication, Unused, __ATOMIC_RELEASE);
        return ENXIO;
    }
    IOLockLock(backend.lock);
    node.io = backend;
    node.dev = dev;
    if (!foreground()) node.io.channel->stop();
    __atomic_store_n(&publication, Ready, __ATOMIC_RELEASE);
    IOLockUnlock(backend.lock);
    return 0;
}

void nodeChangedLocked() {
    if (!published() || node.disabled) return;
    if (!foreground()) {
        node.cancelled = true;
        node.io.channel->stop();
    }
    notifyLocked();
}

void disableNodeLocked() {
    if (!published() || node.disabled) return;
    node.disabled = true;
    node.io.channel->stop();
    notifyLocked();
}

#if !defined(NX_USB_NODE_HOST_TEST) || defined(NX_USB_WORKER_HOST_TEST)
// XNU 12377.121.6 IOService.cpp:579,7469-7602. The resource is a
// withValueNoCopy(SInt32), despite the OSNumber comment in IOKitKeysPrivate.
// Pin it for the full lifetime of a grant. Never use a userspace uid,
// console vnode ownership or the worker thread's credentials as evidence.
ConsoleUser consoleUser(uint32_t user) {
    ConsoleUser out{};
    // These accessors return the raw boot globals. In XNU IOService
    // creates gIOResources only after the registry and keys are ready.
    auto *resources = IOService::getResourceService();
    if (!resources || !user || user == UINT32_MAX) return out;
    auto *root = IORegistryEntry::getRegistryRoot();
    if (!root || !kOSBooleanTrue || !kOSBooleanFalse) return out;
    OSObject *object = resources->copyProperty(kIOConsoleUsersSeedKey);
    OSData *data = OSDynamicCast(OSData, object);
    if (data && data->getLength() == sizeof(int32_t)) {
        auto *seed = static_cast<const int32_t *>(data->getBytesNoCopy());
        if (seed && !(reinterpret_cast<uintptr_t>(seed) & 3)) {
            out.object = object;
            out.seed = seed;
            out.revision = __atomic_load_n(seed, __ATOMIC_ACQUIRE);
        }
    }
    if (!out.revision) {
        if (object) object->release();
        return {};
    }
    OSObject *users = root->copyProperty(kIOConsoleUsersKey);
    OSObject *locked = root->copyProperty(kIOConsoleLockedKey);
    OSArray *array = OSDynamicCast(OSArray, users);
    if (locked == kOSBooleanFalse && array && array->getCount() <= 64) {
        for (unsigned i = 0; i < array->getCount(); ++i) {
            auto *entry = OSDynamicCast(OSDictionary, array->getObject(i));
            if (!entry) { out.audit = 0; break; }
            auto *front = entry->getObject(kIOConsoleSessionOnConsoleKey);
            if (front == kOSBooleanFalse) continue;
            auto *uid = OSDynamicCast(OSNumber, entry->getObject(kIOConsoleSessionUIDKey));
            auto *audit = OSDynamicCast(OSNumber, entry->getObject(kIOConsoleSessionAuditIDKey));
            auto *screen = entry->getObject(kIOConsoleSessionScreenIsLockedKey);
            // The session lock key can be absent when unlocked. The
            // registry root must separately and explicitly say unlocked.
            if (out.audit || front != kOSBooleanTrue || !uid || uid->unsigned64BitValue() != user ||
                !audit || !audit->unsigned64BitValue() || audit->unsigned64BitValue() > INT32_MAX ||
                entry->getObject(kIOConsoleSessionLoginDoneKey) != kOSBooleanTrue ||
                (screen && screen != kOSBooleanFalse)) {
                out.audit = 0;
                break;
            }
            out.audit = audit->unsigned32BitValue();
        }
    }
    if (locked) locked->release();
    if (users) users->release();
    if (!out.current()) out.release();
    return out;
}
void ConsoleUser::release() {
    if (object) static_cast<OSObject *>(object)->release();
    *this = {};
}
bool ConsoleUser::caller(uint32_t user) const {
    if (!current()) return false;
    audit_token_t token{};
    task_get_audit_token(current_task(), &token);
    // Effective and real uid and the GUI audit session. Reject another
    // login of the same account (including a remote shell or passed fd).
    return token.val[1] == user && token.val[3] == user && token.val[6] == audit && current();
}
#endif
} // namespace nx_usb
