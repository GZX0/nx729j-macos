// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J DWC_usb31. Audit the existing single-port CDC ACM layout in
// MDWIDTH words. No FIFO resizing, register IO or event acknowledgement.
#pragma once
#include "NxUsbWire.h"

namespace nx_usb {
enum class FifoStatus : int32_t {
    Ok = 2, Snapshot = -1, NotIdle = -2, Capability = -3, Events = -4,
    Layout = -5, Range = -6, Overlap = -7, Tx0 = -8, Tx1 = -9, Tx2 = -10, Rx = -11
};

// The pinned gadget programs DCFG.DEVSPD for high speed. Check the
// readback after init and before RUN_STOP. At CONNECT_DONE only, check
// the decoded DSTS.CONNECTSPD (HS or either FS encoding). While halted
// the NX729J reports 4, which says nothing about the next connection.
[[nodiscard]] constexpr bool acmDeviceConfig(uint32_t dcfg) { return (dcfg & 7u) == 0; }
[[nodiscard]] constexpr bool acmConnectedSpeed(uint32_t code) {
    return code == 0 || code == 1 || code == 3;
}

// Call with a fresh sample() and inspect() before takeover and again
// after softReset(), before init(). The owner checks VBUS, PHY and DMA
// independently. Only EP0, notification IN 1 and bulk IN/OUT 2 are used.
[[nodiscard]] inline FifoStatus auditFifos(const Report &r, const Wire &w) {
    using Status = FifoStatus;
    if (w.state != 2 || w.hw1 == UINT32_MAX || w.hw6 == UINT32_MAX || w.hw7 == UINT32_MAX)
        return Status::Snapshot;
    // Device mode, no CSR timeout, bus error or outstanding USB IRQ.
    // Require COREIDLE, RXFIFOEMPTY, no save/restore or DCNRD.
    constexpr uint32_t idle = (1u << 23) | (1u << 17);
    if (!dma::detail::halted(r) || (w.gsts & 0xf3u) ||
        (r.status & (idle | (3u << 24) | (1u << 29))) != idle)
        return Status::NotIdle;
    // Link probe: DRD, AWIDTH=64, SDWIDTH=32, MDWIDTH=64, HS UTMI.
    // The event ring needs at least one device interrupter even in poll mode.
    if (r.id != 0x33313130 || (r.hw & 0xffffff03u) != 0x40204002u ||
        ((r.cap >> 2) & 3) != 1 || !dma::detail::endpoints(r.cap, {1, false}) ||
        !((w.hw1 >> 15) & 63)) return Status::Capability;
    // No inherited events, EHB, unaligned counts or unknown bits. The
    // previous owner's event buffer is never drained into the new ring.
    if (w.events) return Status::Events;

    // Linux a79543c1 drivers/usb/dwc3/gadget.c:701-736,2943-2966.
    // GHWPARAMS1.SPRAM_TYPE selects shared RAM0 or split TX RAM1 /
    // RX RAM2. SM8550 vendor kernel c462ef8f gadget.c:800,2707-2730
    // also uses GHWPARAMS7[15:0] and [31:16] for split RAM.
    const bool shared = w.hw1 & (1u << 23);
    const uint32_t txRam = shared ? w.hw6 >> 16 : w.hw7 & 0xffffu;
    const uint32_t rxRam = shared ? txRam : w.hw7 >> 16;
    // Bit 15 is outside the DWC_usb31 depth. Do not interpret a
    // periodic host FIFO (TXFRAMNUM) or an unknown RX layout as device RAM.
    if (!txRam || !rxRam || ((w.tx0 | w.tx1 | w.tx2 | w.rx) & 0x8000u))
        return Status::Layout;

    // OnePlus 99d7077f Sm8750Dwc3/Dwc3Gadget.h and UsbDescriptors.h:
    // EP0 64 B, interrupt IN 16 B, bulk 512 B at HS (64 B at FS).
    // Linux gadget.c:3312-3396 limits IN MPS to 8*(depth-3) and OUT
    // to (8*depth-3*8-16)/3. Apply the same one-packet IN limit to EP0.
    // The IN test is one word stricter than TxFifoPlan.h's single packet.
    constexpr uint32_t minWords[] = {64 / 8 + 3, 16 / 8 + 3, 512 / 8 + 3,
                                     (3 * 512 + 3 * 8 + 16) / 8};
    constexpr Status shortFifo[] = {Status::Tx0, Status::Tx1, Status::Tx2, Status::Rx};
    const uint32_t regs[] = {w.tx0, w.tx1, w.tx2, w.rx};
    struct Span { uint32_t start, end; };
    Span spans[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t start = regs[i] >> 16, words = regs[i] & 0x7fff;
        if (words < minWords[i]) return shortFifo[i];
        // Half-open intervals. Keep the sum wide even at start=0xffff.
        if (start + words > (i == 3 ? rxRam : txRam)) return Status::Range;
        if (i == 3 && !shared) break;
        for (unsigned j = 0; j < i; ++j)
            if (start < spans[j].end && spans[j].start < start + words)
                return Status::Overlap;
        spans[i] = {start, start + words};
    }
    return Status::Ok;
}
} // namespace nx_usb
