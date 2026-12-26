// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NxUsbAcm.h"
#ifndef NX_USB_NODE_HOST_TEST
#include <IOKit/IOLocks.h>
#endif

namespace nx_usb {
// All fields are boot-lifetime. The backend supplies the selected local
// account and checks its current foreground status from trusted state.
// Both callbacks run under lock. They must not sleep, acquire this lock
// again or call the gadget. kickLocked only signals the worker.
struct NodeBackend {
    Acm *channel;
    IOLock *lock;
    uint32_t user;
    void *context;
    bool (*foregroundLocked)(void *, uint32_t);
    void (*kickLocked)(void *);
};

// Call once from a sleepable thread after BSD and the ACM worker are
// ready, with lock released. No registration occurs on file inclusion.
int publishNode(const NodeBackend &backend);

// Call under the same lock as Acm after a poll advances the channel,
// on DTR/disconnect and on every foreground-account change. The gadget
// must retire old USB transfers before delivering a new DTR assertion.
void nodeChangedLocked();

// Permanent for this boot. Wakes waiters and invalidates the session.
// The devfs entry and backend storage stay resident for outstanding fds.
void disableNodeLocked();
} // namespace nx_usb
