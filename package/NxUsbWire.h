// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only preconditions for the NX729J USB device path. No event DMA
// pointers, buffer contents, endpoint commands or global status clears.
#pragma once
#include "NxUsbDma.h"

namespace nx_usb {
struct Wire {
    int32_t state;
    uint32_t gsts, hw1, hw6, hw7, events, general, hs, ss, tx0, tx1, tx2, rx;
};

constexpr uint64_t dwcPage = 0xa60c000, gluePage = 0xa6f8000;
constexpr uint32_t fifoRegs[] = {0x118, 0x144, 0x158, 0x15c, 0x40c, 0x300, 0x304, 0x308, 0x380};
constexpr uint32_t glueRegs[] = {0x808, 0x810, 0x830};

template<unsigned N>
bool allowed(uint64_t pa, uint64_t base, const uint32_t (&offsets)[N]) {
    for (auto off : offsets) if (pa == base + off) return true;
    return false;
}

// Use only the observed DWC_usb31 type with an idle device, one ACM
// function and at least 3 endpoints in each direction. The boot loader's
// TX/RX FIFO values are evidence, never a substitute for post-reset checks.
template<class Read>
Wire inspect(const Report &initial, Read read) {
    Wire result{};
    result.state = -2;
    if (!dma::detail::halted(initial)) return result;
    result.state = -5;
    if (initial.id != 0x33313130 || !dma::detail::endpoints(initial.cap, {1, false})) return result;
    result.state = -3;
    if (!(initial.status & (1u << 23))) return result;
    for (unsigned pass = 0; pass < 2; ++pass) {
        Wire w{};
        w.state = -1;
        uint32_t *const fields[] = {&w.gsts, &w.hw1, &w.hw6, &w.hw7, &w.events, &w.tx0, &w.tx1, &w.tx2, &w.rx,
                                    &w.general, &w.hs, &w.ss};
        const uint32_t *const prev[] = {&result.gsts, &result.hw1, &result.hw6, &result.hw7, &result.events,
                                        &result.tx0, &result.tx1, &result.tx2, &result.rx,
                                        &result.general, &result.hs, &result.ss};
        constexpr unsigned n = sizeof fifoRegs / sizeof *fifoRegs;
        constexpr unsigned count = n + sizeof glueRegs / sizeof *glueRegs;
        static_assert(count == sizeof fields / sizeof *fields && count == sizeof prev / sizeof *prev);
        for (unsigned i = 0; i < count; ++i) {
            const auto pa = i < n ? dwcPage + fifoRegs[i] : gluePage + glueRegs[i - n];
            if (!read(pa, *fields[i]) || *fields[i] == UINT32_MAX) return w;
            if (!i && (w.gsts & 3)) { w.state = -3; return w; }
            if (pass && *fields[i] != *prev[i]) { w.state = -4; return w; }
        }
        // Revalidate clocks before touching the core again. Never retry
        // failed reads. DSTS.SOFFN can change across two good samples.
        Report now{};
        if (detail::clocks(read, now) || detail::core(read, now)) return w;
        now.state = Halted;
        if (!dma::detail::halted(now) || !(now.status & (1u << 23)) ||
            initial.id != now.id || initial.ctl != now.ctl || initial.hw != now.hw ||
            initial.cap != now.cap || initial.dev != now.dev) { w.state = -4; return w; }
        result = w;
    }
    result.state = 2;
    return result;
}
} // namespace nx_usb
