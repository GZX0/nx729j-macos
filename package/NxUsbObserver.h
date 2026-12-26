// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared EE0 observer channels for PM8550B REVID and Type-C. The early
// sampler, charger diagnostics and USB worker run in one kernel image.
#pragma once
#include <stdint.h>

namespace nx_usb {
class ObserverGuard final {
    // No allocation or waiting while another owner holds a peripheral
    // lease. A timed out command may still complete. Retire the channels.
    // -mkernel gives inline variables internal linkage. Keep one strong
    // definition in WifiProbe.cpp for every translation unit to share.
    static uint32_t state; // available, held, poisoned
    bool held;
public:
    ObserverGuard() {
        uint32_t available = 0;
        held = __atomic_compare_exchange_n(&state, &available, 1u, false,
                                           __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    }
    ~ObserverGuard() {
        if (held) __atomic_store_n(&state, 0u, __ATOMIC_RELEASE);
    }
    ObserverGuard(const ObserverGuard &) = delete;
    ObserverGuard &operator=(const ObserverGuard &) = delete;
    bool ready() const { return held; }
    void poison() {
        if (held) __atomic_store_n(&state, 2u, __ATOMIC_RELEASE);
        held = false;
    }
};
} // namespace nx_usb
