// SPDX-License-Identifier: BSD-2-Clause-Patent
// Boot-lifetime handoff. Only the peripheral thread handles USB. Only
// the network worker delivers mbufs or changes IONetworkingFamily state.
#pragma once
#include "NxNcm.h"
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
namespace nx_usb::ncm {
struct Wake {
    IOLock *lock=nullptr;
    unsigned version=0;
    bool prepare(Channel &device) {
        if (lock || device.prepared() || !(lock=IOLockAlloc())) return false;
        return device.prepare({this,
            [](void *p){IOLockLock(static_cast<Wake *>(p)->lock);},
            [](void *p){IOLockUnlock(static_cast<Wake *>(p)->lock);},
            [](void *p){auto *w=static_cast<Wake *>(p);++w->version;IOLockWakeup(w->lock,w,false);}});
    }
    unsigned stamp() {
        IOLockLock(lock);
        const auto value=version;
        IOLockUnlock(lock);
        return value;
    }
    void pause(unsigned stamp,unsigned ms) {
        IOLockLock(lock);
        if (version==stamp) {
            uint64_t deadline=0;
            clock_interval_to_deadline(ms,kMillisecondScale,&deadline);
            (void)IOLockSleepDeadline(lock,this,deadline,THREAD_UNINT);
        }
        IOLockUnlock(lock);
    }
};
extern "C" bool nx_ncm_available(void);
extern "C" bool nx_ncm_attach(Channel *,Wake *);
} // namespace nx_usb::ncm
