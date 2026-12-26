// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 qcom,dwc-usb3-msm, dual PHY, maximum-speed super-speed-plus.
// The gadget itself remains limited to USB 2.0. This never sources VBUS.
#pragma once
#include "NxUsbSession.h"

namespace nx_usb {
namespace dual_detail {
constexpr uint64_t hs = gluePage + 0x810, ss = gluePage + 0x830;
constexpr uint32_t select = 1u << 28, valid = 1u << 20, present = 1u << 24;

// OnePlusOSS SM8550 c462ef8f drivers/usb/dwc3/dwc3-msm-core.c:96-127,
// 6713-6729, 6771 and 6825. For this SS-capable controller notify HS
// first, then SS, in both directions. Preserve the firmware's selector.
// Never take over a partial pair or write GENERAL (PIPE clock selection).
struct Pair {
    uint32_t high, super;
    bool matches(unsigned step) const {
        return step <= 4 && high == (select | ((step == 1 || step == 2) ? valid : 0u)) &&
               super == ((step == 2 || step == 3) ? present : 0u);
    }
    uint32_t next(unsigned step) const {
        if (step == 0) return high | valid;
        if (step == 1) return super | present;
        if (step == 2) return high & ~valid;
        return super & ~present;
    }
};

// Called on a leased, clocked controller. No register IO on a failed
// access, and no device register reads before both role checks.
struct Sample {
    Pair pair;
    uint32_t ctl, gsts, dev, cfg;
    bool sameCore(const Sample &o) const {
        return ctl == o.ctl && gsts == o.gsts && dev == o.dev && cfg == o.cfg;
    }
    template<class Read>
    bool take(Read get, unsigned step, bool dry, bool enabling) {
        uint32_t word;
        constexpr uint32_t idle = (3u << 22) | (1u << 17);
        if (!get(dwcPage + 0x120, word) || word != 0x33313130 ||
            !get(dwcPage + 0x140, word) || word != 0x4020400a ||
            !get(dwcPage + 0x14c, word) || word != 0x10420086 ||
            !get(dwcPage + 0x110, ctl) || (ctl & 0x3800u) != 0x2000u ||
            !get(dwcPage + 0x118, gsts) || (gsts & 0xf3u) ||
            !get(dwcPage + 0x704, dev) || (dev >> 30) ||
            !get(dwcPage + 0x70c, word) ||
            (word & (idle | (3u << 24) | (1u << 29))) != idle ||
            !get(dwcPage + 0x700, cfg)) return false;
        if (!dry && (!acmDeviceConfig(cfg) || (enabling && (cfg & (0x7fu << 3))))) return false;
        return get(gluePage + 0x808, word) && word == 4 &&
               get(hs, pair.high) && get(ss, pair.super) && pair.matches(step);
    }
};
} // namespace dual_detail

// Same lease contract as HsSession, with dualPeripheralReady additionally
// attesting that both PHY paths are held and PIPE is available. Each Bus
// write must recheck the live prerequisites and the exact pair at commit.
template<class Bus>
class DualSession final {
    enum class State { Fresh, Ready, Denied, Open, Retained, Done };
    State state = State::Fresh;
    Bus &bus;
    uint64_t grant = 0;
    bool live() const { return grant && bus.peripheralHeld(grant); }
    Vbus sense() {
        if (!live() || !bus.dualPeripheralReady(grant) || !live()) return Vbus::Unknown;
        const Vbus v = bus.physicalVbus(grant);
        return live() ? v : Vbus::Unknown;
    }
    bool read(uint64_t pa, uint32_t &v) {
        v = UINT32_MAX;
        return live() && bus.readPhysical(pa, v) && v != UINT32_MAX;
    }
    bool transition(unsigned step, bool dry) {
        using namespace dual_detail;
        auto get = [&](uint64_t pa, uint32_t &v) { return read(pa, v); };
        const bool enabling = step == 0;
        const Vbus expected = sense();
        if (expected != Vbus::Present && (enabling || expected != Vbus::Absent)) return false;
        Sample first{}, cur{};
        if (!first.take(get, step, dry, enabling) || sense() != expected ||
            !cur.take(get, step, dry, enabling) || !first.sameCore(cur) || sense() != expected)
            return false;
        if (dry) return true;
        // The verified intermediate pair is the precondition for the
        // second write. Never retry a failed write or guess a rollback.
        for (unsigned i = 0; i < 2; ++i, ++step) {
            const uint64_t pa = i ? ss : hs;
            const uint32_t next = cur.pair.next(step);
            if (!live()) return false;
            state = State::Retained;
            uint32_t echo;
            if (!bus.writeDualScratch(pa, next) || !read(pa, echo) || echo != next ||
                sense() != expected || !cur.take(get, step + 1, false, enabling) ||
                !first.sameCore(cur) || sense() != expected) return false;
        }
        state = enabling ? State::Open : State::Done;
        return true;
    }
public:
    explicit DualSession(Bus &context) : bus(context) {}
    DualSession(const DualSession &) = delete;
    DualSession &operator=(const DualSession &) = delete;
    bool active() const { return state == State::Open; }
    bool retained() const { return state == State::Retained; }
    [[nodiscard]] bool eligible(uint64_t lease) {
        if (state != State::Fresh && state != State::Ready) return false;
        state = State::Denied;
        if (!lease || (grant && grant != lease)) return false;
        grant = lease;
        if (!transition(0, true)) return false;
        state = State::Ready;
        return true;
    }
    [[nodiscard]] bool begin(uint64_t lease) {
        if (state != State::Ready) return false;
        state = State::Denied;
        return grant == lease && transition(0, false);
    }
    [[nodiscard]] bool restore(uint64_t lease) {
        if (!active()) return false;
        state = State::Retained;
        return grant == lease && transition(2, false);
    }
};
} // namespace nx_usb
