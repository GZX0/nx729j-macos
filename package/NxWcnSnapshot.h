// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J CNSS and bt-qca-converged describe separate BT and WLAN SW_CTRL
// signals. The fixed-size PE report predates this distinction.
#pragma once
#include <stdint.h>

namespace nx_wcn {
constexpr unsigned first = 76, last = 96, stride = 0x1000;
constexpr unsigned offset = first * stride;
// The existing sheng mapping ends immediately before GPIO 96. Map just the
// relevant TLMM pages, including WAKE#, rounded to a 16 KiB boundary.
constexpr unsigned span = ((last - first + 1) * stride + 0x3fff) & ~0x3fffu;
static_assert((offset & 0x3fff) == 0, "unaligned NX729J TLMM base");

struct Pin {
    uint32_t cfg, io;
    uint32_t packed() const { return cfg | (io << 16); }
};
struct Pins {
    // Linux v6.18.66 sm8550.dtsi qup_uart14_cts_rts / qup_uart14_default.
    Pin uart[4];  // CTS, RTS, TX, RX. No UART registers are mapped.
    Pin wlanEn, btEn, btSw, wlanSw, perst, clkreq, wake;
    uint32_t legacyWord() const {
        // Keep PE gpio80 / gpio82 / gpio94 in their original byte lanes.
        return wlanEn.io | (btSw.io << 8) | (perst.io << 16);
    }
};

template<unsigned PinNumber>
inline Pin readPin(const volatile uint32_t *base) {
    static_assert(PinNumber >= first && PinNumber <= last, "GPIO outside NX729J WCN window");
    const volatile uint32_t *pin = base + (PinNumber - first) * stride / sizeof(uint32_t);
    // Function, drive, pull and output enable. IO holds input and output latches.
    return {pin[0] & 0x3ffu, pin[1] & 3u};
}

inline Pins sample(const volatile uint32_t *base) {
    return {{readPin<76>(base), readPin<77>(base), readPin<78>(base), readPin<79>(base)},
            readPin<80>(base), readPin<81>(base), readPin<82>(base), readPin<83>(base),
            readPin<94>(base), readPin<95>(base), readPin<96>(base)};
}
}  // namespace nx_wcn
