// SPDX-License-Identifier: BSD-2-Clause-Patent
// No hardware. Exercise the SPMI observer and WlanPower with synthetic rails.
#include "NxWcnReadiness.h"
#include "PowerBoard.inc"

// Deliberately use an encoding unrelated to millivolts. An off regulator
// retains a nonzero selector different from the backend's saved AP vote.
static constexpr uint16_t kinds[] = {0x1c01, 0x0402, 0x2203, 0x0304, 0x1c05, 0x2206, 0x2107, 0x0408, 0x1013};
static bool decode(uint16_t page, uint16_t kind, uint16_t raw, uint16_t &mv) {
    for (unsigned i = 0; i < 8; ++i) {
        if (candidate[i] != page || kinds[i] != kind || raw < 0x8000) continue;
        mv = raw - 0x8000;
        return true;
    }
    return false;
}

static Observation sweep(const PowerSample &sample) {
    uint32_t core[0x3000 / 4] = {0x70000001, 768}, cnfg[768] = {};
    for (unsigned i = 0; i < pages; ++i) {
        core[BR_APID_MAP / 4 + i] = uint32_t(candidate[i]) << 8;
        cnfg[i] = 1;  // observer access with no EE0-owned APIDs
    }
    auto read = [&](unsigned i, uint8_t offset, uint8_t *byte) {
        assert(i < pages);
        if (offset == 4) *byte = kinds[i] >> 8;
        else if (offset == 5) *byte = uint8_t(kinds[i]);
        else if (i == gpio3) {
            *byte = offset == 0x46 ? 0x80 : offset == 0x40 ? 1 : offset == 0x42 ? 5 : offset == 0x44 ? 2 : 0;
        } else {
            const auto &rail = sample.rail[i];
            const bool on = rail.state == Supply::InheritedOn || rail.state == Supply::OwnedOn;
            const uint16_t raw = on ? 0x8000 + rail.mv : 0x354;
            if (offset == 8 || offset == 0x46) *byte = on ? 0x80 : 0;
            else *byte = offset == 0x40 ? uint8_t(raw) : raw >> 8;
        }
        return 0;
    };
    Observation o{};
    auto log = [](unsigned, int, unsigned err, const Reading &) { assert(!err); };
    assert(observe({core, cnfg, 0}, read, log, o) == 2);
    return o;
}

static void previousBoot() {
    // The original 12d/d2 report had no per-page metadata.
    Observation old{};
    old.valid = 0x12d; old.failed = 0xd2;
    old.enabled = old.regulated = 0x28;
    old.selector[0] = old.selector[2] = 0x354;
    old.selector[3] = 0x3c4; old.selector[5] = 0x740;
    old.clock = 0x800000; old.clockMux = 4;
    const auto r = spmiReadiness(-4, old);
    assert(!r.complete && r.clockEnabled && r.unknown == 0xd2 && r.sharedBlocked == 0xd2);
    assert(r.clockRoute == ClockRoute::Mismatch);
    assert(r.wlanOff == 5 && r.offCount() == 2);
    assert(!corroboratesPower(-4, old, Board{}.s, decode));
}

static void clockRouting() {
    const auto s = Board{}.s;
    const auto good = sweep(s);
    assert(good.clock == 0x800001 && good.clockMux == 0x0205);
    for (unsigned i = 0; i < 40; ++i) {
        auto o = good;
        // Flip each sampled bit independently, including the inversion flag.
        if (i < 24) o.clock ^= 1u << i;
        else o.clockMux ^= 1u << (i - 24);
        const bool mismatch = i < 2 || (i >= 8 && i <= 10) || i == 23 ||
                              (i >= 24 && i <= 26) || (i >= 32 && i <= 35) || i == 39;
        assert(spmiReadiness(2, o).clockRoute == (mismatch ? ClockRoute::Mismatch : ClockRoute::Matched));
        assert(corroboratesPower(2, o, s, decode) == !mismatch);
    }
    auto o = good;
    o.clock = 0x800000; o.clockMux = 4;
    assert(!corroboratesPower(2, o, s, decode)); // even when the owner reports a live clock
    o = good; o.kinds[gpio3] = 0x1009;
    assert(spmiReadiness(2, o).clockRoute == ClockRoute::Unknown);
    o = good; memset(o.kinds, 0, sizeof o.kinds);
    assert(spmiReadiness(2, o).clockRoute == ClockRoute::Unknown);
    o = good; o.valid = 0xff; o.failed = 0x100; o.errors = Denied << 24;
    o.clock = o.clockMux = 0;
    assert(spmiReadiness(-4, o).clockRoute == ClockRoute::Unknown);
}

static void failures() {
    const auto s = Board{}.s;
    const auto good = sweep(s);
    auto reject = [&](const Observation &o, int status = 2) {
        assert(!corroboratesPower(status, o, s, decode));
    };
    assert(corroboratesPower(2, good, s, decode));
    assert(!good.owned && good.enabled == 0xfa);
    const auto r = spmiReadiness(2, good);
    assert(r.complete && !r.sharedBlocked && !r.unknown && r.wlanOff == 5);
    for (int status = -4; status < 2; ++status) reject(good, status);
    auto o = good;
    o.errors = 1; reject(o);
    o = good; o.owned = 0x200; reject(o);
    o = good; o.failed = 1; reject(o);
    o = good; o.valid |= 0x200; reject(o);
    o = good; o.enabled |= 0x100; reject(o);
    o = good; o.clock = 0; reject(o);
    o = good; o.clockMux = 0x10000; reject(o);
    o = good; o.selector[1] = 0x10000; reject(o);
    o = good; o.selector[1] = s.rail[1].mv; reject(o); // no direct cast
    o = good; o.selector[1] += 8; reject(o);
    o = good; o.kinds[1] ^= 1; reject(o); // correct class, unknown subtype
    o = good; memset(o.kinds, 0, sizeof o.kinds); reject(o);
    o = {}; o.valid = 3; o.failed = 4; o.errors = Timeout << 6;
    o.kinds[0] = kinds[0]; o.kinds[1] = kinds[1];
    reject(o, -3);
    const auto partial = spmiReadiness(-3, o);
    assert(partial.unknown == 0xfc && partial.wlanOff == 1 && partial.sharedBlocked == 0xfa);
    for (unsigned i = 0; i < pages; ++i) {
        o = good; o.kinds[i] = 0xffff; reject(o);
        if (i == gpio3) continue;
        const unsigned bit = 1u << i;
        o = good; o.enabled ^= bit; reject(o);
        assert(spmiReadiness(2, o).unknown == bit);
        o = good; o.regulated ^= bit; reject(o);
        assert(spmiReadiness(2, o).unknown == bit);
        o = good; o.enabled ^= bit; o.regulated ^= bit; reject(o);
        if (bit & 0xfa) assert(spmiReadiness(2, o).sharedBlocked == bit);
        o = good;
        o.valid &= ~bit; o.failed = bit; o.errors = Denied << (3 * i);
        o.enabled &= ~bit; o.regulated &= ~bit; o.selector[i] = 0;
        reject(o, -4);
        assert(spmiReadiness(-4, o).unknown == bit && !(spmiReadiness(-4, o).wlanOff & bit));
    }
    o = good; o.owned = 0x1ff;
    // An EE0 APID never grants the missing lease, clock or original AP vote.
    auto unverified = s; unverified.exclusive = false;
    assert(!corroboratesPower(2, o, unverified, decode));
    unverified = s; unverified.sleepClockLive = false;
    assert(!corroboratesPower(2, o, unverified, decode));
    for (unsigned i = 0; i < 12; ++i) {
        unverified = s; unverified.rail[i].state = Supply::Unknown;
        assert(!corroboratesPower(2, o, unverified, decode));
        unverified.rail[i].state = Supply::OwnedOn;
        assert(!corroboratesPower(2, o, unverified, decode));
    }
}

struct ObservedBoard : Board {
    unsigned sharedLossAt = 0;
    bool read(PowerSample &out) {
        PowerSample held{};
        if (!Board::read(held)) return false;
        auto o = sweep(held);
        if (reads == sharedLossAt) o.regulated &= ~(1u << 4); // S4G, also UFS
        if (!corroboratesPower(2, o, held, decode)) return false;
        out = held;
        return true;
    }
};

static void lifecycleWithObserver() {
    fixture();
    const char *trace[] = {"ABW.wba", "BW.wb", "AW.wa", "W.w"};
    for (unsigned inherited = 0; inherited < 4; ++inherited) {
        ObservedBoard b;
        if (inherited & 1) b.s.rail[0] = {Supply::InheritedOn, 1000};
        if (inherited & 2) b.s.rail[2] = {Supply::InheritedOn, 980};
        const auto r = spmiReadiness(2, sweep(b.s));
        assert(r.offCount() == 2 - (inherited & 1) - (inherited >> 1));
        WlanPower<ObservedBoard> power(b);
        assert(power.start(db, sizeof db) && power.stop());
        assert(!strcmp(b.trace, trace[inherited]) && b.ap[0] == 0x601 && b.ap[1] == 0x802);
    }
    ObservedBoard first;
    first.sharedLossAt = 1;
    WlanPower<ObservedBoard> before(first);
    assert(!before.start(db, sizeof db) && !first.used && !first.leased);
    ObservedBoard later;
    later.sharedLossAt = 2;
    WlanPower<ObservedBoard> during(later);
    assert(!during.start(db, sizeof db) && during.phase() == PowerPhase::Held && later.leased);
    assert(!strcmp(later.trace, "A")); // no second request, pin change or blind restore
    ObservedBoard limits;
    limits.s.rail[5].mv = 1856; // decoded by the synthetic backend, below the model minimum
    WlanPower<ObservedBoard> low(limits);
    assert(!low.start(db, sizeof db) && !limits.used);
}

int main() {
    previousBoot();
    clockRouting();
    failures();
    lifecycleWithObserver();
}
