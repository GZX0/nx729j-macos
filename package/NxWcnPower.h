// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 chip_cfg@1 only. No production backend, no MMIO, no PCIe
// enumeration. Keep separate from the sheng WCN owner and boot arguments.
#pragma once
#include "NxWcnRails.h"

namespace nx_wcn {
enum class Supply : uint8_t { Unknown, InheritedOn, RestorableOff, OwnedOn };
struct Rail {
    // On implies enabled, in regulation and stable under the lease. Off
    // requires a saved and exactly restorable AP vote, including mode and
    // voltage. Neither PMIC readback nor an idle TCS establishes that vote.
    Supply state;
    uint16_t mv;  // hardware selector in mV when on, not an ADC reading
    uint8_t ownedMode = 0;  // confirmed AP mode for OwnedOn
};
enum class WlanPin : uint8_t { Unknown, RestorableLow, OwnedHigh };
struct PowerSample {
    // Identity must include the six-supply NX729J wiring. Neither A17
    // nor the NX729J Linux DTS routes the generic seventh vddio1p2.
    // Reject an unaccounted supply even if the PCI device ID matches.
    bool nx729jA17_1107, exclusive, pdcQuiescent, tcs0Available;
    bool usbHealthy, ufsHealthy, btOff, pcieIdle, perstLow, sleepClockLive;
    WlanPin gpio80;
    Rail rail[12];  // same order as NxWcnRails.h
    uint32_t s5gBase, s2gBase;  // trusted board routing independent of supplied cmd-db
};

enum class WlanSupply : uint8_t { S5G, S2G };
struct Vote {
    WlanSupply supply;
    uint32_t base;
    uint16_t mv;
    uint8_t mode;
};
// Rejected guarantees NO side effects. A partial change, lost completion
// or uncertain result must be Unknown, including on a restore.
enum class Change : uint8_t { Unknown, Rejected, Applied };
enum class PowerPhase : uint8_t { Idle, Starting, Powered, Stopping, Held };

// One serialized sleepable owner. claim/release change bookkeeping only.
// Backend must pin all inherited dependencies and exclude other radio,
// AP and PDC writers across the whole session. A17's wlan_pdc table also
// targets S5G/S2G, despite no other named consumers of these regulators.
// Every operation must recheck ownership atomically, wait for completion
// and retain the original AP/pin state until release. false means restore
// that exact state, never a generic zero vote. Leave the object and lease
// live in Held for external diagnosis. No automatic retry or destructor I/O.
template<class Backend>
class WlanPower {
    Backend &io;
    PowerPhase phase_ = PowerPhase::Idle;
    PowerSample initial{};
    // NX729J DTS (KFCheems fcd37871) sets HPM on these two PM8550VS
    // outputs. Linux v6.18.66 qcom-rpmh-regulator.c maps it to PWM (7).
    Vote votes[2] = {{WlanSupply::S5G, 0, 1000, 7}, {WlanSupply::S2G, 0, 980, 7}};
    bool owned[2] = {}, enabled = false;

    bool routes(const uint8_t *db, size_t bytes) {
        int32_t masks[3];
        if (bytes != 0x20000 || checkDatabase(db, bytes, masks)) return false;
        for (unsigned n = 0; n < 2; ++n) {
            QcomRpmhResource r{};
            if (qcom_cmd_db_find(db, bytes, resources[n * 2], &r)) return false;
            votes[n].base = r.address;
        }
        // Also reject aliases under names outside the 15 observed resources.
        // checkDatabase has already checked every slave's entry bounds.
        unsigned hits[2] = {};
        for (unsigned i = 0; i < 8; ++i) {
            const uint8_t *s = db + 8 + 16 * i;
            if (!word(s)) break;
            const uint8_t *entry = db + 144 + word(s + 2);
            for (unsigned j = 0; j < word(s + 6); ++j, entry += 24) {
                const uint32_t addr = word(entry + 16) | uint32_t(word(entry + 18)) << 16;
                for (unsigned n = 0; n < 2; ++n)
                    if (((votes[n].base ^ addr) & 0xffff0u) == 0) ++hits[n];
            }
        }
        return hits[0] == 1 && hits[1] == 1;
    }

    bool valid(const PowerSample &s) const {
        // Require inherited PMK8550 GPIO3 sleep clock, BT off, PERST#
        // asserted and GPIO80 mux/drive verified by the board backend.
        // Nothing here programs clock, PCIe, BT, UFS or USB hardware.
        if (!s.nx729jA17_1107 || !s.exclusive || !s.pdcQuiescent || !s.tcs0Available ||
            !s.usbHealthy || !s.ufsHealthy || !s.btOff || !s.pcieIdle || !s.perstLow ||
            !s.sleepClockLive || s.gpio80 != (enabled ? WlanPin::OwnedHigh : WlanPin::RestorableLow) ||
            s.s5gBase != votes[0].base || s.s2gBase != votes[1].base) return false;
        // A17 static CNSS requests, regulator limits and PMIC selector
        // steps. Shared S4E/G and S6G may already have a higher vote.
        // S4G feeds UFS, S6G feeds L15B (eUSB2) and L3E is shared too.
        constexpr struct { uint16_t min, max, step; } limits[] = {
            {1000,1000,4}, {1800,1800,8}, {980,980,4}, {950,984,4}, {1350,1352,4}, {1900,2000,8},
            {880,880,8}, {1200,1200,8}, {1200,1200,8}, {1200,1200,8}, {880,920,8}, {2504,2504,8},
        };
        for (unsigned i = 0; i < 12; ++i) {
            const Rail r = s.rail[i], old = initial.rail[i];
            if ((i == 0 || i == 2) && old.state == Supply::RestorableOff) {
                if (!owned[i / 2]) {
                    if (r.state != Supply::RestorableOff) return false;
                    continue;
                }
                if (r.state != Supply::OwnedOn || r.ownedMode != votes[i / 2].mode) return false;
            } else if (r.state != Supply::InheritedOn || r.mv != old.mv) return false;
            if (r.mv < limits[i].min || r.mv > limits[i].max || r.mv % limits[i].step) return false;
        }
        return true;
    }

    bool check() {
        PowerSample current{};
        return io.read(current) && valid(current);
    }
    bool hold() {
        phase_ = PowerPhase::Held;
        return false;
    }
    bool unwind() {
        phase_ = PowerPhase::Stopping;
        if (enabled || owned[0] || owned[1]) {
            if (!check()) return hold();
            if (enabled) {
                if (io.wlanEn(false) != Change::Applied) return hold();
                enabled = false;
                if (!check()) return hold();
            }
            for (unsigned i = 2; i-- > 0;) {
                if (!owned[i]) continue;
                if (io.vote(votes[i], false) != Change::Applied) return hold();
                owned[i] = false;
                if (!check()) return hold();
            }
        }
        io.release();
        phase_ = PowerPhase::Idle;
        return true;
    }
    bool fail(Change c = Change::Rejected) {
        if (c != Change::Rejected) return hold();
        unwind();
        return false;
    }

public:
    explicit WlanPower(Backend &backend) : io(backend) {}
    WlanPower(const WlanPower &) = delete;
    WlanPower &operator=(const WlanPower &) = delete;
    PowerPhase phase() const { return phase_; }

    // Caller supplies an immutable copy of the full A17 cmd-db.
    bool start(const uint8_t *db, size_t bytes) {
        if (phase_ != PowerPhase::Idle || !routes(db, bytes) || !io.claim()) return false;
        phase_ = PowerPhase::Starting;
        initial = {};
        if (!io.read(initial) || !valid(initial)) return fail();
        // Linux v6.18.66 pwrseq-qcom-wcn.c: regulators, clock, WLAN_EN,
        // then the 7850's 100 ms delay. NX729J has six external supplies,
        // no separate vddio1p2. Recheck the inherited clock after each vote.
        for (unsigned i = 0; i < 2; ++i) {
            if (initial.rail[2 * i].state == Supply::InheritedOn) continue;
            const Change result = io.vote(votes[i], true);
            if (result != Change::Applied) return fail(result);
            owned[i] = true;
            if (!check()) return hold();
        }
        const Change result = io.wlanEn(true);
        if (result != Change::Applied) return fail(result);
        enabled = true;
        if (!check()) return hold();
        const uint64_t before = io.nowMs();
        const bool slept = io.sleepMs(100);
        const uint64_t after = io.nowMs();
        if (!slept || after < before || after - before < 100) return fail();
        if (!check()) return hold();
        phase_ = PowerPhase::Powered;
        return true;
    }

    bool stop() { return phase_ == PowerPhase::Powered && unwind(); }
};
}  // namespace nx_wcn
