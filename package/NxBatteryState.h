// SPDX-License-Identifier: BSD-2-Clause-Patent
// The ADSP thread owns the protocol. Other threads copy only this value.
#pragma once
#include <stdint.h>

namespace nx_battery {
struct Reading {
    static constexpr uint64_t maxAgeMs = 30000;
    unsigned phase = 0;
    int percent = -1, usb = -1, status = -1;
    int uv = INT32_MIN, ua = INT32_MIN, deciC = INT32_MIN;
    uint64_t sampledMs = 0;
    uint64_t completedMs = 0;
    // Optional pack metadata. A new battery can legitimately report zero.
    int cycles = -1;

    template<class View> static Reading capture(const View &v) {
        return {unsigned(v.phase), v.capacity, v.usbOnline, v.status, v.voltageUv,
                v.currentUa, v.temperatureDeciC, v.sampledMs, v.completedMs};
    }
    Reading fresh(uint64_t now, uint64_t lifetime) const {
        if (percent < 0 || (now >= sampledMs && now - sampledMs < lifetime)) return *this;
        Reading expired{};
        expired.phase = 8; // Sample::Expired
        return expired;
    }
    // USB presence and actual charge state are independent. A full round
    // can report discharge with USB attached. Never invert the signed
    // current as the tablet gauge does. Do not estimate remaining time.
    bool publishable() const {
        if (percent < 0 || percent > 100 || (usb != 0 && usb != 1) ||
            status < 1 || status > 4 || uv < 1000 || uv == INT32_MAX ||
            ua == INT32_MIN || ua == INT32_MAX || deciC == INT32_MIN || deciC == INT32_MAX)
            return false;
        // STATUS and CURRENT_NOW come from separate GETs. A cable transition
        // can split them across two power states. Do not publish contradictory
        // directions at IOPMPowerSource's mA precision. Zero is inconclusive.
        // NX729J: KFCheems/nx729j-mainline-linux@fcd3787, docs/
        // BYPASS_CHARGING_REVERSE_ENG.md (USB online, -188/0/+38 mA).
        if (status == 1) return usb == 1 && milliamps() >= 0;
        if (status == 2) return milliamps() <= 0;
        return true;
    }
    bool charging() const { return status == 1; }
    int millivolts() const { return uv / 1000; }
    int milliamps() const { return ua / 1000; }
};
} // namespace nx_battery
// Return the monotonic time used to check freshness, in milliseconds.
extern "C" uint64_t nx_battery_copy(nx_battery::Reading *);
