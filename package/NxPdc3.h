// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 AP PDC v3.0 pin 6 only. Linux qcom-pdc.c programs the type
// with the parent masked. Never clear a possible real watchdog edge.
// Bus requires a positively granted AP bank lock, a registered/masked
// rising GIC parent, a confirmed SPI486 edge route and a stopped DSP.
// No software MMIO fallback. Never program the second shared word.
#pragma once
#include "NxAdspWatchdog.h"

namespace nx_adsp {
struct Pdc3 {
    enum Outcome : uint8_t { Off, Armed, Ineligible, Busy, Uncertain };
    static constexpr uint32_t version = 0x30000;
    static constexpr uint32_t bit = 1u << Pdc6::pin;
    static constexpr uint32_t high = 4, rising = 6;
    static constexpr bool candidate(uint32_t ver, uint32_t cfg, uint32_t bank) {
        // Only the reset state seen on this phone. A shared bank of
        // all ones after enabling would be indistinguishable from a
        // failed bus read. Leave already enabled firmware routes alone.
        return ver == version && cfg == high && !(bank & bit) && (bank | bit) != UINT32_MAX;
    }
    // The original bank is intentionally not saved for teardown. Any
    // other pin can have changed legally since acquisition. Re-read it
    // under the same exclusive lock at release and clear this bit only.
    Outcome state = Off;
    bool changed = false, enabled = false;

    // All bus calls run under the caller's ownership lease. The lease
    // must also cover any other AP user that could write the bank.
    template<class Bus> Outcome arm(Bus &b) {
        if (state != Off || changed || enabled) return state;
        Words start{};
        if (!snapshot(b, start)) return state = Busy;
        if (!candidate(start.ver,start.cfg,start.bank)) return state = Ineligible;
        Words typed = start;
        typed.cfg = rising;
        if (!replace(b,start,typed,Pdc6::configOffset,rising)) return state = Uncertain;
        changed = true;
        Words active = typed;
        active.bank |= bit;
        if (!replace(b,typed,active,Pdc6::bankOffset,active.bank)) return state = Uncertain;
        enabled = true;
        return state = Armed;
    }
    // Require PAS shutdown success or proof the DSP was never released
    // from reset. Faults or lost ownership leave the instance quarantined.
    template<class Bus> Outcome release(Bus &b) {
        if (state != Armed || !changed || !enabled) return state;
        Words active{};
        if (!snapshot(b,active) || active.ver != version || active.cfg != rising || !(active.bank & bit))
            return state = Uncertain;
        Words typed = active;
        typed.bank &= ~bit;
        if (!replace(b,active,typed,Pdc6::bankOffset,typed.bank)) return state = Uncertain;
        enabled = false;
        Words start = typed;
        start.cfg = high;
        if (!replace(b,typed,start,Pdc6::configOffset,high)) return state = Uncertain;
        changed = false;
        return state = Off;
    }
private:
    struct Words {
        uint32_t ver, cfg, bank;
        uint32_t spi = UINT32_MAX;
        bool same(const Words &w) const {
            return ver==w.ver && cfg==w.cfg && bank==w.bank && spi==w.spi;
        }
    };
    template<class Bus> static bool held(Bus &b) {
        return b.owned() && b.stopped() && b.maskedQuiet(Pdc6::intid);
    }
    template<class Bus> static bool quiet(Bus &b, Words &s) {
        uint32_t spi=UINT32_MAX;
        // The lease or masked state can change while readSpi is in flight,
        // including the last check before a write. As in nxReadPdc6, reject
        // movement anywhere in the shared word during this operation.
        if (!held(b) || !b.readSpi(Pdc6::spiOffset,spi) || Pdc6::spiLevel(spi)!=0 ||
            !held(b) || (s.spi!=UINT32_MAX && s.spi!=spi)) return false;
        s.spi=spi;
        return true;
    }
    template<class Bus> static bool snapshot(Bus &b, Words &out) {
        for (unsigned pass=0;pass<2;++pass) {
            Words s{};
            if (!quiet(b,s) || !b.read(Pdc6::versionOffset,s.ver) || s.ver!=version ||
                !quiet(b,s) || !b.read(Pdc6::configOffset,s.cfg) || s.cfg==UINT32_MAX ||
                !quiet(b,s) || !b.read(Pdc6::bankOffset,s.bank) || s.bank==UINT32_MAX ||
                !quiet(b,s)) return false;
            if (pass && !s.same(out)) return false;
            out=s;
        }
        return true;
    }
    template<class Bus>
    static bool replace(Bus &b, const Words &from, const Words &to, unsigned offset, uint32_t value) {
        Words w{};
        return snapshot(b,w) && w.same(from) && b.writeSync(offset,value) &&
               snapshot(b,w) && w.same(to);
    }
};
} // namespace nx_adsp
