// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J fan tachometer. One input level cannot establish rotation or speed.
// A read-only TLMM window is sufficient. No IRQ, pin or power changes.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#endif

namespace nx_fan {
// Kalama pinctrl@f000000 + kalama_groups[174].ctl_reg. IO is at +4.
constexpr uint64_t tachAddress = 0x0f000000ULL + 0x1ae000;
constexpr uint32_t expected = 0x1c3;  // GPIO input, pull-up, 16 mA drive setting

// Optional existing observations of PM8550 LPG3. The producer must have
// verified the peripheral identity, APID and both reads. No SPMI access here.
struct Pwm {
    bool valid = false;
    unsigned ppid = 0, offset = 0, before = 0, after = 0;
    int enabled() const {
        if (!valid || ppid != 0x1eb || offset != 0x46 || before != after ||
            (before & ~0x86u) || (before & 6u) == 6u) return -1;
        return (before >> 7) & 1u;  // LPG output only, irrespective of fan supply
    }
};

enum class State { Invalid, Changed, Foreign, Mux, Output, Pull, Drive, Unknown, Ok };

// Linux v6.18 drivers/pinctrl/qcom/pinctrl-sm8550.c PINGROUP and
// pinctrl-msm.c msm_pinmux_set_mux. On a shared pad, bit 12 set means
// TLMM has claimed it. Neither ownership nor pin settings are changed here.
constexpr uint32_t egpioPresent = 1u << 11, egpioEnable = 1u << 12;
constexpr uint32_t shared = egpioPresent | egpioEnable, strongPull = 1u << 13;

inline State configuration(uint32_t cfg) {
    if (cfg == ~0u) return State::Invalid;
    if ((cfg & ~(0x3ffu | shared | strongPull)) || (cfg & shared) == egpioEnable)
        return State::Unknown;
    if ((cfg & shared) == egpioPresent) return State::Foreign;
    if (cfg & (15u << 2)) return State::Mux;
    if (cfg & (1u << 9)) return State::Output;
    if ((cfg & (strongPull | 3u)) != 3u) return State::Pull;
    return (cfg & ~shared) == expected ? State::Ok : State::Drive;
}

// Optional independently validated falling-edge count. A complete window
// requires no lost edges, reset, sleep, or pin ownership/configuration
// change. Linux DTS specifies two falling edges/rev, but the vendor's
// 500 ms conversion differs. Require a calibrated PPR and upper bound.
// There is deliberately no counter producer or interrupt setup here.
struct TachWindow {
    bool complete = false;
    uint32_t cfg = 0, fallingEdges = 0, elapsedUs = 0;
    unsigned calibratedPpr = 0, maxRpm = 0;

    int rpm(uint32_t verifiedCfg) const {
        if (!complete || cfg != verifiedCfg || configuration(cfg) != State::Ok ||
            calibratedPpr != 2 || !maxRpm || maxRpm > 0x7fffffffu ||
            fallingEdges < calibratedPpr || fallingEdges == ~0u ||
            elapsedUs < 500000 || elapsedUs == ~0u) return -1;
        const uint64_t pulsesPerMinute = uint64_t(fallingEdges) * 60000000;
        const uint64_t divisor = uint64_t(elapsedUs) * calibratedPpr;
        if (pulsesPerMinute > uint64_t(maxRpm) * divisor) return -1;
        const uint64_t value = (pulsesPerMinute + divisor / 2) / divisor;
        return value ? int(value) : -1;
    }
};

struct Snapshot {
    State state = State::Invalid;
    unsigned cfg = 0, end = 0;
    int level = -1, pwmEnabled = -1;

    static const char *signal(int value) {
        return value == 0 ? "0" : value == 1 ? "1" : "na";
    }

    int report(char *text, unsigned size, TachWindow tach = {}) const {
        if (!text || !size) return -EINVAL;
        text[0] = 0;
        const char *status;
        switch (state) {
        case State::Ok: status = "ok"; break;
        case State::Changed: status = "changed"; break;
        case State::Foreign: status = "egpio"; break;
        case State::Mux: status = "mux"; break;
        case State::Output: status = "output"; break;
        case State::Pull: status = "pull"; break;
        case State::Drive: status = "drive"; break;
        case State::Unknown: status = "unknown"; break;
        default: return -EIO;
        }
        const bool ready = state == State::Ok && cfg == end && configuration(cfg) == State::Ok &&
                           (level == 0 || level == 1);
        const int speed = ready ? tach.rpm(cfg) : -1;
        char rpm[12] = "na";
        if (speed >= 0) snprintf(rpm, sizeof rpm, "%d", speed);
        // Keep both raw words. Masking to ten bits silently hid EGPIO ownership.
        const int n = snprintf(text, size, "FAN st=%s cfg=%08x end=%08x level=%s pwm_en=%s rpm=%s",
                               status, cfg, end, ready ? signal(level) : "na", signal(pwmEnabled), rpm);
        if (n > 0 && unsigned(n) < size) return n;
        text[0] = 0;
        return -EOVERFLOW;
    }
};

inline Snapshot decode(uint32_t before, uint32_t io, uint32_t after, Pwm pwm = {}) {
    // IO bit 1 is the output latch. Reject unexpected upper bits.
    if (before == ~0u || after == ~0u || (io & ~3u)) return {};
    const State state = before == after ? configuration(before) : State::Changed;
    return {state, before, after, state == State::Ok ? int(io & 1u) : -1, pwm.enabled()};
}

// Window has the same read-only interface as nx_tsens::Region. No access
// to INTR_CFG (+8), INTR_STATUS (+12), neighboring pins or PMIC windows.
template<class Window>
inline Snapshot sample(Pwm pwm = {}) {
    Window pin;
    if (!pin.open(tachAddress)) return {};
    const uint32_t before = pin.read(0);
    if (before == ~0u) return {};
    const uint32_t io = configuration(before) == State::Ok ? pin.read(4) : 0;
    const uint32_t after = pin.read(0);
    return decode(before, io, after, pwm);
}
} // namespace nx_fan
