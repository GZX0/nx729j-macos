// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opt-in NX729J HS-only device session. No role change, regulator,
// mux, PHY, SuperSpeed or DMA programming. Never take over a session.
#pragma once
#include "NxUsbFifo.h"

namespace nx_usb {
enum class Vbus { Unknown, Absent, Present };

// SM8550 OnePlusOSS c462ef8f drivers/usb/dwc3/dwc3-msm-core.c:6713-6729
// sets HS UTMI_OTG_VBUS_VALID and adds SS LANE0_PWR_PRESENT at SuperSpeed
// or above. The limit in :714-739 is a platform limit. DCFG.DEVSPD=HS
// alone does not establish it. Even the Wire snapshot (4/10000000/0)
// cannot establish that bit 20 alone is sufficient on this SS-capable
// board. Bus::hsPeripheralReady must verify an independent HS-only path
// with its clocks, PHY and mux already usable, or return false.
//
// Bus::physicalVbus must sample a live external source detector. Neither
// boot arguments, a cached report, cable orientation nor QSCRATCH are
// evidence. Return Unknown without a verified detector. The exclusive
// lease pins role, clocks and power and serializes all reads and ordered
// writes with the board's disconnect/ownership handling. The adapter
// must refuse a write if the grant or prerequisites change at commit.
template<class Bus>
class HsSession final {
    static constexpr uint64_t hsCtrl = gluePage + 0x810;
    static constexpr uint32_t selector = 1u << 28, valid = 1u << 20;
    enum class State { Fresh, Ready, Open, Done, Denied, Retained };
    enum class Check { DryRun, Enable, Restore };
    struct Probe {
        uint32_t ctl, gsts, dev, cfg, hs;
        bool sameCore(const Probe &o) const {
            return ctl == o.ctl && gsts == o.gsts && dev == o.dev && cfg == o.cfg;
        }
    };
    Bus &bus;
    uint64_t grant = 0;
    State state = State::Fresh;

    bool live() const { return grant && bus.peripheralHeld(grant); }
    Vbus sense() {
        if (!live() || !bus.hsPeripheralReady(grant) || !live()) return Vbus::Unknown;
        const Vbus v = bus.physicalVbus(grant);
        return live() ? v : Vbus::Unknown;
    }
    bool read(uint64_t pa, uint32_t &word) {
        return live() && bus.readPhysical(pa, word) && word != UINT32_MAX;
    }
    bool probe(Check check, uint32_t expected, Probe &p) {
        uint32_t word;
        // Exact DWC_usb31 and DRD geometry observed on this device.
        // Establish both configured and current role before device MMIO.
        if (!read(dwcPage + 0x120, word) || word != 0x33313130 ||
            !read(dwcPage + 0x140, word) || word != 0x4020400a ||
            !read(dwcPage + 0x110, p.ctl) || (p.ctl & 0x3800u) != 0x2000u ||
            !read(dwcPage + 0x118, p.gsts) || (p.gsts & 0xf3u)) return false;
        // Halted, idle, RX FIFO empty, no save/restore or DCNRD.
        // CONNECTSPD can be stale until CONNECT_DONE.
        constexpr uint32_t idle = (3u << 22) | (1u << 17);
        if (!read(dwcPage + 0x704, p.dev) || (p.dev & (3u << 30)) ||
            !read(dwcPage + 0x70c, word) ||
            (word & (idle | (3u << 24) | (1u << 29))) != idle ||
            !read(dwcPage + 0x700, p.cfg)) return false;
        if (check != Check::DryRun && !acmDeviceConfig(p.cfg)) return false;
        if (check == Check::Enable && (p.cfg & (0x7fu << 3))) return false;
        // Leave GENERAL bit 2 uninterpreted. Reject any other layout,
        // including an inherited active session or a changed SS path.
        return read(gluePage + 0x808, word) && word == 4 &&
               read(gluePage + 0x830, word) && word == 0 &&
               read(hsCtrl, p.hs) && p.hs == expected;
    }
    bool verify(Check check, Probe &last, Vbus &v) {
        const uint32_t expected = check == Check::Restore ? selector | valid : selector;
        v = sense();
        if (v != Vbus::Present && !(check == Check::Restore && v == Vbus::Absent)) return false;
        Probe first{};
        return probe(check, expected, first) && sense() == v &&
               probe(check, expected, last) && first.sameCore(last) && sense() == v;
    }
    bool change(Check check) {
        Probe before{}, after{};
        Vbus v;
        if (!verify(check, before, v)) return false;
        const uint32_t next = check == Check::Enable ? before.hs | valid : before.hs & ~valid;
        // A failed store can have reached the device. Do not retry or
        // roll back an uncertain store, even from the destructor.
        if (!live()) return false;
        state = State::Retained;
        uint32_t echo;
        if (!bus.writeScratch(hsCtrl, next) ||
            !read(hsCtrl, echo) || echo != next || sense() != v ||
            !probe(check, next, after) || !before.sameCore(after) || sense() != v) return false;
        state = check == Check::Enable ? State::Open : State::Done;
        return true;
    }
public:
    explicit HsSession(Bus &context) : bus(context) {}
    HsSession(const HsSession &) = delete;
    HsSession &operator=(const HsSession &) = delete;
    bool active() const { return state == State::Open; }
    bool retained() const { return state == State::Retained; }

    // Read-only before softReset and again after reset. The old DCFG
    // may still specify another speed until the gadget's initDevice.
    [[nodiscard]] bool eligible(uint64_t lease) {
        if (state != State::Fresh && state != State::Ready) return false;
        state = State::Denied;
        if (!lease || (grant && lease != grant)) return false;
        grant = lease;
        Probe p{};
        Vbus v;
        if (!verify(Check::DryRun, p, v)) return false;
        state = State::Ready;
        return true;
    }
    // Called once after gadget init and all FIFO, event ring and DMA
    // checks, immediately before RUN_STOP. No lazy activation on poll.
    [[nodiscard]] bool begin(uint64_t lease) {
        if (state != State::Ready) return false;
        state = State::Denied;
        return lease == grant && change(Check::Enable);
    }
    // Only after halt under the same lease. A confirmed detach is fine
    // if power and control were retained. Unknown VBUS never permits IO.
    [[nodiscard]] bool restore(uint64_t lease) {
        if (!active()) return false;
        state = State::Retained;
        return lease == grant && change(Check::Restore);
    }
};
} // namespace nx_usb
