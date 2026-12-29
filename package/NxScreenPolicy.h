// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only the device-wide idle delay. No control of manual lock or unlock.
#pragma once
#include "NxScreenPreference.h"

namespace nx_screen {
constexpr uint32_t never = 0x7fffffffu;
enum class Result { Saved, Denied, Invalid, Unsupported, Fault };

// Authorize the current caller, not the process which opened a connection.
// No user-supplied field, including a nonempty credential, confers access.
template <typename Ops>
Result set(Ops &ops, const uint64_t *inputs, uint32_t count, uint32_t outputs) {
    if (!ops.authorized()) return Result::Denied;
    if (!inputs || count != 3 || outputs) return Result::Invalid;
    // MobileKeyBag on this device uses handle -3. Do not write a global
    // preference for a user-specific bag or accept truncated handles.
    if (inputs[0] != uint64_t(-3) && inputs[0] != uint64_t(uint32_t(-3)))
        return Result::Unsupported;
    if (!inputs[1] || !inputs[2] || inputs[2] > maxBytes ||
        inputs[1] > UINT64_MAX - inputs[2]) return Result::Invalid;
    const auto n = size_t(inputs[2]);
    uint8_t bytes[maxBytes];
    Preference request{};
    const bool valid = ops.copy(inputs[1], bytes, n) && parse(bytes, n, request);
    volatile uint8_t *p = bytes;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
    if (!valid) return Result::Invalid;
    if (request.seconds != 0 && request.seconds != never) return Result::Unsupported;
    if (!ops.authorized()) return Result::Denied;
    return ops.persist(request.seconds) ? Result::Saved : Result::Fault;
}
} // namespace nx_screen
