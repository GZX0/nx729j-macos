// SPDX-License-Identifier: BSD-2-Clause-Patent
// Passive SM8550 PMIC GLINK observer. Linux drivers/soc/qcom/pmic_glink_altmode.c
// (usbc_notify, pmic_glink_altmode_sc8280xp_notify). No PAN_EN, ACK, mux or PHY I/O.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace nx_alt {
struct Sample {
    // This bounds the age of a diagnostic event. A quiet port may still be attached.
    static constexpr uint64_t freshnessMs = 30000;
    uint64_t received = 0;
    unsigned events = 0;
    uint16_t svid = 0;
    uint8_t orientation = 2, mux = 0, pin = 0, hpd = 0, irq = 0;
    bool listening = false;

    static uint32_t word(const uint8_t *p) {
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    bool observe(const uint8_t *p, size_t length, uint64_t now) {
        // Accept the one physical connector only. SVID is the high half of
        // hdr.opcode, never infer DisplayPort from the body or a cable alone.
        if (!listening || !p || length != 32 || word(p) != 32780 || word(p + 4) != 2 ||
            p[8] != 0x16 || p[12] != 0 || p[14] > 4) return false;
        const uint16_t sid = uint16_t(word(p + 8) >> 16);
        const bool dp = p[14] == 2 || p[14] == 3;
        if (dp && (sid != 0xff01 || (p[20] & 63u) > 6)) return false;
        if (events != UINT32_MAX) ++events;
        received = now;
        svid = sid;
        mux = p[14];
        orientation = mux && p[13] <= 1 ? p[13] : 2;
        // MUX_NO_CONN with DP SVID also means disconnect. Do not retain HPD.
        pin = dp ? p[20] & 63u : 0;
        hpd = dp ? (p[20] >> 6) & 1u : 0;
        irq = dp ? p[20] >> 7 : 0;
        return true;
    }
    bool fresh(uint64_t now) const {
        return listening && events && now >= received && now - received < freshnessMs;
    }
    const char *state(uint64_t now) const {
        if (!listening) return "offline";
        if (!events) return "no-events";
        if (!fresh(now)) return "expired";
        if (!mux) return "disconnected";
        if (mux == 2 || mux == 3) return "dp";
        return mux == 1 ? "usb" : "tunnel";
    }
};
} // namespace nx_alt
