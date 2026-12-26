// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 alt_sleep_clk, PMK8550 GPIO3. Register fields from
// Linux v6.18.66 drivers/pinctrl/qcom/pinctrl-spmi-gpio.c.
// No MMIO backend, automatic retry, VRM vote or GPIO programming on boot.
#pragma once
#include "NxWcnSpmi.h"

namespace nx_wcn {
enum class RouteState { Idle, Inherited, Routed, Retained };

// Owner must serialize the SPMI bus, independently confirm a quiescent
// WLAN and BT, and hold exclusive pinctrl ownership until release. A
// transaction timeout poisons that lease; never guess whether it completed.
// The backend authorizes only the exact EE0 APID and register in each call.
template<class Owner>
class SleepClock {
    static constexpr uint16_t page = 0x0ba;
    static constexpr uint8_t offsets[] = {0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46};
    struct Fields {
        uint8_t value[7];
        bool same(const Fields &b) const {
            for (unsigned i = 0; i < 7; ++i) if (value[i] != b.value[i]) return false;
            return true;
        }
    };
    Owner &io;
    int apid = -1;
    uint16_t kind = 0;
    Fields saved{}, current{};
    RouteState phase = RouteState::Idle;

    bool owned() {
        return apid >= 0 && apid < 768 && io.ownsQuiescent(page, apid);
    }
    bool read(uint8_t reg, uint8_t &v) {
        return owned() && io.read(page, apid, reg, v);
    }
    bool stable(Fields &out) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            Fields f{};
            uint8_t type = 0, sub = 0;
            if (!read(4, type) || !read(5, sub) || type != 0x10 || sub < 0x10 || sub > 0x13 ||
                (uint16_t(type) << 8 | sub) != kind) return false;
            for (unsigned i = 0; i < 7; ++i) if (!read(offsets[i], f.value[i])) return false;
            if (pass && !f.same(out)) return false;
            out = f;
        }
        return true;
    }
    bool put(unsigned index, uint8_t value) {
        Fields before{}, after{};
        if (!stable(before) || !current.same(before) || !owned() ||
            !io.write(page, apid, offsets[index], value)) return false;
        current.value[index] = value;
        return stable(after) && current.same(after);
    }
    bool retain() {
        phase = RouteState::Retained;
        return false;
    }
public:
    explicit SleepClock(Owner &owner) : io(owner) {}
    SleepClock(const SleepClock &) = delete;
    SleepClock &operator=(const SleepClock &) = delete;
    RouteState state() const { return phase; }

    // Only the exact A17 idle pattern or a fully inherited route. Confirm
    // VIN0, DTEST off and a board-approved output driver. Do not change
    // supply, drive, DTEST, master enable, or any other pin. Set source and
    // bias before switching to output, return to input first on teardown.
    bool route(const br_arbiter &bus) {
        if (phase != RouteState::Idle || bus.ee || !bus.core || !bus.cnfg ||
            bus.core[0] != 0x70000001u || (bus.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK) != 768)
            return false;
        bool ee0 = false;
        apid = observerId(bus, 768, page, ee0);
        if (!ee0 || !owned()) return false;
        uint8_t type = 0, sub = 0;
        if (!read(4, type) || !read(5, sub)) return retain();
        if (type != 0x10 || sub < 0x10 || sub > 0x13) return false;
        kind = uint16_t(type) << 8 | sub;
        if (!stable(saved)) return retain();
        const auto *p = saved.value;
        if (p[1] || p[3] || p[6] != 0x80 || !io.acceptDrive(kind, p[5])) return false;
        current = saved;
        if (p[0] == 1 && p[2] == 5 && p[4] == 2) {
            phase = RouteState::Inherited;
            return true;
        }
        if (p[0] != 0 || p[2] != 4 || p[4] != 0) return false;
        if (!put(4, 2) || !put(2, 5) || !put(0, 1)) return retain();
        phase = RouteState::Routed;
        return true; // a route alone does not assert sleepClockLive
    }

    bool restore() {
        if (phase == RouteState::Inherited) {
            phase = RouteState::Idle;
            return true;
        }
        if (phase != RouteState::Routed) return false;
        if (!put(0, saved.value[0]) || !put(2, saved.value[2]) || !put(4, saved.value[4]))
            return retain();
        phase = RouteState::Idle;
        return true;
    }
};
} // namespace nx_wcn
