// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single sleepable XNU polling thread. Owner, Worker, their IOLock and
// published node must survive for this boot, even when run() returns.
#pragma once
#include "NxUsbNode.h"
#ifndef NX_USB_WORKER_HOST_TEST
#include "NxUsbOwner.h"
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/errno.h>
#endif

namespace nx_usb {
template<class Bus,class Device=Owner<Bus>> class Worker final {
    Device &owner;
    const uint32_t uid;
    IOLock *lock = nullptr;
    ConsoleUser grant{};
    unsigned started = 0;
    bool published = false, opened = false;

    static bool foreground(void *context, uint32_t user) {
        auto &w = *static_cast<Worker *>(context);
        return user == w.uid && w.grant.current();
    }
    static bool caller(void *context) {
        auto &w = *static_cast<Worker *>(context);
        return w.grant.caller(w.uid);
    }
    static void kick(void *context) {
        auto &w = *static_cast<Worker *>(context);
        // First kick is the successful open. Once any session was
        // claimed, a changed console seed requires hardware teardown.
        w.opened = true;
        IOLockWakeup(w.lock, &w, true);
    }
    // Never release an OSObject or enter IOKit registry code with the
    // node mutex held. Callbacks see an empty grant during refresh.
    int refresh() {
        auto previous = grant;
        grant = {};
        IOLockUnlock(lock);
        previous.release();
        auto next = consoleUser(uid);
        IOLockLock(lock);
        grant = next;
        if (published || !grant.current()) return 0;
        const NodeBackend backend{&owner.pipe(), lock, uid, this, foreground, kick, caller};
        IOLockUnlock(lock);
        const int err = publishNode(backend);
        IOLockLock(lock);
        published = !err;
        return err;
    }
    void revoke() {
        owner.pipe().stop();
        if (published) nodeChangedLocked();
    }
    int pollLoop(void (*notify)(void *),void *context) {
        unsigned retry = 0;
        for (;;) {
            if (!grant.current()) {
                revoke();
                if (opened) return EACCES;
                // Keep servicing USB control events before login. Limit
                // registry lookups while the console is unavailable.
                if (!retry) {
                    const bool existed=published;
                    const int err = refresh();
                    if (err) return err;
                    if (!existed && published && notify) notify(context);
                    retry = 50;
                }
                --retry;
            }
            if (!grant.current() && opened) return EACCES;
            if (!owner.poll()) return EIO;
            if (!grant.current()) {
                // Discard DTR assertions while nobody is logged in.
                // A future login needs a fresh low-to-high transition.
                revoke();
                if (opened) return EACCES;
            } else if (published) {
                nodeChangedLocked();
            }
            uint64_t deadline;
            clock_interval_to_deadline(1, kMillisecondScale, &deadline);
            IOLockSleepDeadline(lock, this, deadline, THREAD_UNINT);
        }
    }
public:
    Worker(Device &device, uint32_t user) : owner(device), uid(user) {}
    Worker(const Worker &) = delete;
    Worker &operator=(const Worker &) = delete;
    // Call once after Owner::start(). No retry or release of pinned
    // memory on error. Owner::phase() reports a retained controller.
    int run(void (*notify)(void *)=nullptr,void *context=nullptr) {
        if (__atomic_exchange_n(&started, 1u, __ATOMIC_ACQ_REL)) return EBUSY;
        if (owner.phase() != Phase::Online) return ENXIO;
        if (uid != 501 || !(lock = IOLockAlloc())) {
            owner.halt();
            return uid == 501 ? ENOMEM : EINVAL;
        }
        IOLockLock(lock);
        const int err = pollLoop(notify,context);
        if (published) disableNodeLocked();
        owner.pipe().stop();
        auto previous = grant;
        grant = {};
        // poll() may already have halted on a lost VBUS. Do not retry
        // a failed session restoration or free a retained mapping.
        if (owner.phase() == Phase::Online || owner.phase() == Phase::Retained)
            owner.halt();
        IOLockUnlock(lock);
        previous.release();
        return err;
    }
};
} // namespace nx_usb
