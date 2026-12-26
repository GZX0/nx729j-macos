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

// Linux v6.18.66 drivers/clk/qcom/{gcc-sm8550,gdsc}.c. All four domains
// specify POLL_CFG_GDSCR. Preserve both completion bits, including the
// indeterminate cases. The legacy PE record still contains raw GDSCR.
constexpr unsigned gccBytes = 0x80000;
template<unsigned Offset>
inline uint32_t gccWord(const volatile uint32_t *gcc) {
    static_assert(Offset < gccBytes && !(Offset & 3), "invalid NX729J GCC offset");
    return gcc[Offset / 4];
}

// GCC only, even if the domains and clocks look live. These samples do
// not establish ownership of a controller or the state of external rails.
inline void sampleDomains(const volatile uint32_t *gcc, volatile int32_t (&out)[6]) {
    // CFG_GDSCR[16:15] = POWER_UP_COMPLETE, POWER_DOWN_COMPLETE.
    out[0] = (gccWord<0x6b008>(gcc) >> 15) & 3;  // PCIe0
    out[1] = (gccWord<0x6c004>(gcc) >> 15) & 3;  // PCIe0 PHY
    out[2] = (gccWord<0x39008>(gcc) >> 15) & 3;  // USB30 primary
    out[3] = (gccWord<0x5001c>(gcc) >> 15) & 3;  // USB3 PHY
    out[4] = gccWord<0x39000>(gcc) & 1;          // USB30 primary BCR
    // CBCR.CLK_OFF, independent of the local enable bit on voted clocks.
    out[5] = (gccWord<0x39018>(gcc) >> 31)       // master
           | (gccWord<0x39088>(gcc) >> 31) << 1  // cfg_noc
           | (gccWord<0x3908c>(gcc) >> 31) << 2  // aggre
           | (gccWord<0x39028>(gcc) >> 31) << 3  // mock_utmi
           | (gccWord<0x39024>(gcc) >> 31) << 4; // sleep
}
}  // namespace nx_wcn
