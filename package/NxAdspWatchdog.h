// SPDX-License-Identifier: BSD-2-Clause-Patent
// Passive PDC6 decoding and a one-shot ADSP watchdog event latch.
// No MMIO, interrupt registration, PAS calls or assertions of ownership.
#pragma once
#include <stdint.h>

namespace nx_adsp {
struct Pdc6 {
    // NX729J vendor_boot and SM8550 qcom,pdc-ranges. Offsets relative
    // to the AP's PDC window. Linux v6.18 drivers/irqchip/qcom-pdc.c.
    static constexpr unsigned pin = 6, spi = 480 + pin, intid = 32 + spi;
    static constexpr unsigned versionOffset = 0x1000, configOffset = 0x110 + 4 * pin, bankOffset = 0x10;
    static constexpr uint32_t perPinEnable = 0x30200;
    // A17 qcom-pdc.ko's second resource uses SPI numbers, not INTIDs or
    // PDC pin indices. Bit zero means edge, one means level. No writes.
    static constexpr uint64_t spiBase=0x174000f0;
    static constexpr unsigned spiBytes=0x64, spiOffset=4*(spi/32);
    static constexpr uint32_t spiMask=1u<<(spi%32);
    static constexpr int spiLevel(uint32_t word) {
        return word==UINT32_MAX ? -1 : int((word&spiMask)!=0);
    }
    static_assert(spiOffset==0x3c && spiOffset+4<=spiBytes && spiMask==0x40,"A17 SPI486");
    int trigger = -1, enabled = -1;

    // Supply only a coherent snapshot. No bank read is needed on 3.2+.
    // Treat an absent or all-ones legacy bank as unknown, never enabled.
    static constexpr Pdc6 decode(uint32_t version, uint32_t config, uint32_t bank0 = UINT32_MAX) {
        if (!version || version == UINT32_MAX || config == UINT32_MAX) return {};
        const int type = int(config & 7u);
        // Reserved encodings 1, 3 and 5 are not Linux IRQ trigger flags.
        const int trigger = (type == 7 || !(type & 1)) ? type : -1;
        const int enabled = version >= perPinEnable ? int((config >> 3) & 1u)
                            : bank0 == UINT32_MAX ? -1 : int((bank0 >> pin) & 1u);
        return {trigger, enabled};
    }

    // ArmCpu.cpp spiAttachUnlocked returns group 1, enabled and edge in
    // bits 0..2, plus the priority byte. This does not test pending state.
    constexpr bool matches(unsigned id, uint32_t flags) const {
        return trigger == 6 && enabled == 1 && id == intid && (flags & ~0xff00u) == 7u;
    }
};

// The IRQ handler may run before armcpu_spi_attach returns. Keep a
// permanent instance for the handler. Only edge() runs in IRQ context.
// All transitions move forward, so no later worker step can erase a fault.
class Watchdog {
public:
    enum State : uint32_t {
        Unchecked, Attached, Starting, AwaitReady, Running, Cleanup, Retired,
        Rejected, EarlyEdge, Fault, CleanupEdge
    };

    State state() const { return State(__atomic_load_n(&word, __ATOMIC_ACQUIRE)); }
    bool tripped() const {
        const State s = state();
        return s == EarlyEdge || s == Fault;
    }
    bool confirm(const Pdc6 &pdc, int attachResult, unsigned id, uint32_t flags) {
        if (attachResult || !pdc.matches(id, flags)) {
            advance(Unchecked, Rejected);
            return false;
        }
        return advance(Unchecked, Attached);
    }
    bool beginStart() { return advance(Attached, Starting); } // before ADSP PAS auth/reset
    bool started() { return advance(Starting, AwaitReady); } // only after PAS success
    bool ready() { return advance(AwaitReady, Running); }    // only after SMP2P ready
    bool allowHandover() const {
        const State s = state();
        return s == AwaitReady || s == Running;
    }
    bool allowClients() const { return state() == Running; }

    // Return true once to wake the worker. An early edge vetoes startup.
    // A fault wins over a concurrent ready, handover or GLINK event.
    bool edge() {
        uint32_t old = state();
        while (old < Retired) {
            const State next = old < Starting ? EarlyEdge : old == Cleanup ? CleanupEdge : Fault;
            if (replace(old, next)) return next != CleanupEdge;
        }
        return false;
    }

    // Cleanup is a local lifetime boundary. NX729J has not sent an SMP2P
    // stop request. A watchdog during cleanup provides no evidence of a
    // stop acknowledgement or a successful PAS shutdown.
    void beginCleanup() {
        uint32_t old = state();
        while (old < Cleanup && !replace(old, Cleanup)) {}
    }
    void retire() { advance(Cleanup, Retired); } // after handler is quiesced

private:
    static_assert(__atomic_always_lock_free(sizeof(uint32_t), nullptr), "IRQ state must be lock-free");
    uint32_t word = Unchecked;
    bool replace(uint32_t &old, State next) {
        return __atomic_compare_exchange_n(&word, &old, uint32_t(next), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    bool advance(uint32_t old, State next) { return replace(old, next); }
};
} // namespace nx_adsp
