// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 APPS RSC DRV2. A snapshot cannot establish an IRQ route,
// controller ownership, the state of a supply or permission to send a vote.
#pragma once
#include <stdint.h>

namespace nx_wcn {
enum class Drv2Read : uint8_t { Ok = 0, Timeout = 1, Error = 2 };
enum class Drv2State : int32_t {
    Unobserved = 0, Sampling = 1, Idle = 2,
    ReadError = -1, Timeout = -2, Changed = -3, Unsupported = -4, Invalid = -5,
    Pending = -6, ForeignIrq = -7, Busy = -8, Wait = -9, Tcs2Enabled = -10, Tcs0Masked = -11
};
struct Drv2Snapshot {
    struct Tcs { uint32_t wait, control, status, enabled; };
    uint32_t version, config, irqEnable, irqStatus;
    Tcs tcs[3];
    // Report every concurrent issue, irrespective of the primary state.
    enum : uint32_t {
        WaitMask = 7u, BusyMask = 7u << 4, Pending = 1u << 8, ForeignIrq = 1u << 9,
        Tcs2Enabled = 1u << 10, Tcs0Masked = 1u << 11
    };
    uint32_t issues;
};

// Captured under the WLAN owner locks on a successful claim only. This
// stays fixed across firmware I/O, the proxy vote and its later release.
// Compare only at rest: TCS1 temporarily changes IRQ_ENABLE while voting.
struct Drv2Handoff {
    uint32_t version, config, irqEnable, wait0, wait2;
    bool matchesIdle(const Drv2Snapshot &d) const {
        return version && d.version == version && d.config == config &&
               d.irqEnable == irqEnable && !d.irqStatus && !(d.issues & ~Drv2Snapshot::WaitMask) &&
               d.tcs[0].wait == wait0 && !d.tcs[1].wait && d.tcs[2].wait == wait2;
    }
};

namespace drv2_detail {
inline Drv2Read result(bool ok) { return ok ? Drv2Read::Ok : Drv2Read::Error; }
inline Drv2Read result(Drv2Read value) { return value; }
// Do not accidentally treat an errno-style integer as a bool.
template<class T> Drv2Read result(T) = delete;

inline Drv2State classify(Drv2Snapshot &s) {
    using S = Drv2Snapshot;
    for (unsigned i = 0; i < 3; ++i) {
        const auto &t = s.tcs[i];
        if (t.wait) s.issues |= 1u << i;
        if (t.status != 1 || t.control || t.enabled) s.issues |= 1u << (i + 4);
    }
    if (s.irqStatus) s.issues |= S::Pending;
    if ((s.irqEnable | s.irqStatus) & ~7u) s.issues |= S::ForeignIrq;
    // The Goodix poller requires TCS2 masked. A later TCS0 read would
    // require bit 0 enabled and a separate, verified interrupt owner.
    if (s.irqEnable & 4u) s.issues |= S::Tcs2Enabled;
    if (!(s.irqEnable & 1u)) s.issues |= S::Tcs0Masked;
    if (s.issues & S::Pending) return Drv2State::Pending;
    if (s.issues & S::ForeignIrq) return Drv2State::ForeignIrq;
    if (s.issues & S::BusyMask) return Drv2State::Busy;
    if (s.issues & S::WaitMask) return Drv2State::Wait;
    if (s.issues & S::Tcs2Enabled) return Drv2State::Tcs2Enabled;
    if (s.issues & S::Tcs0Masked) return Drv2State::Tcs0Masked;
    return Drv2State::Idle;
}
} // namespace drv2_detail

// Map at least 0x2000 read-only at 0x17a20000. read(offset, uint32_t&)
// must bound each access and return bool (true for success) or Drv2Read.
// No polling or retries. On failure out stays empty and failedOffset
// identifies the first rejected access. Only a stable pair publishes data.
template<class Read>
Drv2State observeDrv2(Read &&read, Drv2Snapshot &out, uint32_t *failedOffset = nullptr) {
    out = {};
    // OnePlusOSS/android_kernel_oneplus_sm8550 c462ef8f, drivers/soc/qcom/
    // rpmh-rsc.c:54-58,218-235,1529-1536 and rpmh-internal.h:22.
    // Active only. End each pass with IRQ_STATUS. Never read IRQ_CLEAR,
    // command contents, response data or the sleep, wake and fast-path TCS.
    constexpr uint32_t offsets[] = {
        0, 0xc, 0xd00,
        0xd20, 0xd24, 0xd28, 0xd2c,
        0xfc0, 0xfc4, 0xfc8, 0xfcc,
        0x1260, 0x1264, 0x1268, 0x126c,
        0xd04
    };
    constexpr unsigned count = sizeof offsets / sizeof *offsets;
    uint32_t first[count]{};
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < count; ++i) {
            const uint32_t off = offsets[i];
            if (failedOffset) *failedOffset = off;
            uint32_t value = UINT32_MAX;
            const auto rc = drv2_detail::result(read(off, value));
            if (rc == Drv2Read::Timeout) return Drv2State::Timeout;
            if (rc != Drv2Read::Ok) return Drv2State::ReadError;
            if (value == UINT32_MAX) return Drv2State::Invalid;
            if (pass && value != first[i]) return Drv2State::Changed;
            if (off == 0 && ((value >> 16) & 255) != 3) return Drv2State::Unsupported;
            if (off == 0xc) {
                // Capacity, not an assignment. A17 has 3 active + 2 sleep
                // + 2 wake + 1 fast path. The touch request needs 3 commands.
                const unsigned slots = (value >> (6 * 2)) & 63, commands = value >> 27;
                if (slots < 8 || slots > 32 || commands < 3 || commands > 16)
                    return Drv2State::Unsupported;
            }
            if (!pass) first[i] = value;
        }
    }
    if (failedOffset) *failedOffset = UINT32_MAX;
    out.version = first[0];
    out.config = first[1];
    out.irqEnable = first[2];
    out.irqStatus = first[15];
    for (unsigned i = 0; i < 3; ++i) {
        const auto *p = &first[3 + 4 * i];
        out.tcs[i] = {p[0], p[1], p[2], p[3]};
    }
    return drv2_detail::classify(out);
}
} // namespace nx_wcn
