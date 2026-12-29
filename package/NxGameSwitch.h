// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J red switch. An explicit query observes two existing GPIO inputs.
// No pin, interrupt, power, HID or performance changes.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#endif

namespace nx_game {
// HyperOS4 DTBO 14, fragment 61, gpio_keys_nubia/game_sw: TLMM 17/85.
// Kalama's 0xf000000 + kalama_groups[].ctl_reg is equivalent to
// mainline SM8550's 0xf100000 + 0x1000 * pin. GPIO_IN_OUT is at +4.
constexpr uint64_t address17 = 0x0f111000, address85 = 0x0f155000;

// The vendor DT requests 30 ms. Match the longer 50 ms used by
// KFCheems/nx729j-mainline-linux scripts/nx-gamesw.c. Six observations
// can reject sampled changes, but cannot exclude edges between samples.
constexpr unsigned intervalMs = 10, intervals = 5;
enum class State { Unavailable, Busy, Invalid, Config, Changed, Equal, Ok };

struct Snapshot {
    State state = State::Unavailable;
    uint32_t cfg17 = 0, cfg85 = 0;
    unsigned bit17 = 0, bit85 = 0;

    int report(char *text, unsigned size) const {
        if (!text || !size) return -EINVAL;
        text[0] = 0;
        const char *status;
        const char *position = "unknown";
        switch (state) {
        case State::Busy: return -EBUSY;
        case State::Invalid: status = "invalid"; break;
        case State::Config: status = "config"; break;
        case State::Changed: status = "changed"; break;
        case State::Equal: status = "equal"; break;
        case State::Ok:
            status = "ok";
            position = bit17 ? "down" : "up";
            break;
        default: return -EIO;
        }
        const bool stable = state == State::Ok || state == State::Equal;
        const int n = snprintf(text, size,
            "GAME st=%s pos=%s gpio17=%s gpio85=%s cfg17=%03x cfg85=%03x",
            status, position, stable ? (bit17 ? "1" : "0") : "na",
            stable ? (bit85 ? "1" : "0") : "na", cfg17, cfg85);
        if (n > 0 && unsigned(n) < size) return n;
        text[0] = 0;
        return -EOVERFLOW;
    }
};

// Only pull and drive strength may vary between board configurations.
// Reject alternate functions (including QUP I2C), output enable and
// unrecognized fields. Never try to turn an unsuitable pin into an input.
inline bool input(uint32_t cfg) { return !(cfg & ~0x1c3u); }

template<class Window, class Pause>
Snapshot sample(Pause pause) {
    Window a, b;
    if (!a.open(address17) || !b.open(address85)) return {};
    Snapshot s;
    for (unsigned i = 0; i <= intervals; ++i) {
        if (i && !pause(intervalMs)) return {State::Busy};
        const uint32_t ca = a.read(0), cb = b.read(0);
        if (ca == ~0u || cb == ~0u) return {State::Invalid, ca, cb};
        if (i && (ca != s.cfg17 || cb != s.cfg85)) return {State::Changed, ca, cb};
        if (!input(ca) || !input(cb)) return {State::Config, ca, cb};
        const uint32_t x = a.read(4), y = b.read(4);
        // Bit 1 is the output latch. The input level occupies bit 0.
        if ((x | y) & ~3u) return {State::Invalid, ca, cb};
        const uint32_t endA = a.read(0), endB = b.read(0);
        if (endA == ~0u || endB == ~0u) return {State::Invalid, endA, endB};
        if (ca != endA || cb != endB ||
            (i && ((x & 1u) != s.bit17 || (y & 1u) != s.bit85)))
            return {State::Changed, endA, endB};
        s = {State::Equal, ca, cb, x & 1u, y & 1u};
    }
    if (s.bit17 != s.bit85) s.state = State::Ok;
    return s;
}
} // namespace nx_game
