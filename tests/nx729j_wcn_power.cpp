// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxWcnPower.h"
#include <assert.h>
#include <string.h>

using namespace nx_wcn;
static uint8_t db[0x20000];
static uint8_t *entry(unsigned i) { return db + 144 + i * 24; }
static void put16(uint8_t *p, unsigned v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
static void put32(uint8_t *p, unsigned v) { put16(p, v); put16(p + 2, v >> 16); }
static void fixture() {
    memset(db, 0, sizeof db);
    put32(db, 1);
    put32(db + 4, QCOM_CMD_DB_MAGIC);
    for (unsigned i = 0; i < resourceCount; ++i) {
        uint8_t *slave = db + (i < 12 ? 8 : i < 14 ? 24 : 40);
        const unsigned kind = i < 12 ? 4 : i < 14 ? 3 : 5;
        put16(slave, kind);
        put16(slave + 2, 24 * (i < 12 ? 0 : i < 14 ? 12 : 14));
        put16(slave + 4, 0x400);
        put16(slave + 6, i < 12 ? 12 : i < 14 ? 2 : 1);
        memcpy(entry(i), resources[i], strlen(resources[i]));
        put32(entry(i) + 16, kind * 0x10000 + 16 * i);
        if (i < 12) {
            if (i == 0 || i == 2) {
                put16(entry(i) + 20, 4);
                put16(entry(i) + 22, i * 8);
                put32(db + 144 + 0x400 + i * 8, 1); // full VRM, not XOB
            }
            continue;
        }
        put16(entry(i) + 20, 8);
        put16(entry(i) + 22, i * 8);
        uint8_t *aux = db + 144 + 0x400 + i * 8;
        if (kind == 3) put16(aux + 2, 0x100);
        else { put32(aux, 1000); put16(aux + 4, 16); }
    }
}

// A, B = S5G and S2G, W = GPIO80, lowercase = restore, '.' = wait.
struct Board {
    PowerSample s = {
        true, true, true, true, true, true, true, true, true, true, WlanPin::RestorableLow,
        {{Supply::RestorableOff, 0}, {Supply::InheritedOn, 1800}, {Supply::RestorableOff, 0},
         {Supply::InheritedOn, 952}, {Supply::InheritedOn, 1352}, {Supply::InheritedOn, 1904},
         {Supply::InheritedOn, 880}, {Supply::InheritedOn, 1200}, {Supply::InheritedOn, 1200},
         {Supply::InheritedOn, 1200}, {Supply::InheritedOn, 880}, {Supply::InheritedOn, 2504}},
        0x40000, 0x40020,
    };
    bool leased = false, sleepOk = true, losePdc = false;
    unsigned claims = 0, reads = 0, failRead = 0, used = 0;
    uint64_t clock = 500, wake = 600;
    char trace[32] = {}, reject = 0, uncertain = 0, wrongLevel = 0;
    // Exact original vote is owned by the backend. These synthetic saved
    // values deliberately differ from the on-state and aggregate readback.
    unsigned ap[2] = {0x601, 0x802}, saved[2] = {};
    bool claim() {
        ++claims;
        if (leased) return false;
        leased = true;
        memcpy(saved, ap, sizeof saved);
        return true;
    }
    void release() {
        assert(leased && !memcmp(saved, ap, sizeof saved));
        leased = false;
    }
    bool read(PowerSample &out) {
        assert(leased);
        out = s;
        return ++reads != failRead;
    }
    Change record(char op) {
        assert(leased && used + 1 < sizeof trace);
        trace[used++] = op;
        return op == reject ? Change::Rejected : op == uncertain ? Change::Unknown : Change::Applied;
    }
    Change vote(const Vote &v, bool on) {
        assert(s.gpio80 == WlanPin::RestorableLow);
        const unsigned n = v.supply == WlanSupply::S5G ? 0 : 1;
        assert(v.mode == 7 && v.base == 0x40000 + 32 * n && v.mv == (n ? 980 : 1000));
        Rail &r = s.rail[n * 2];
        assert(r.state == (on ? Supply::RestorableOff : Supply::OwnedOn));
        const char op = char((on ? 'A' : 'a') + n);
        const Change result = record(op);
        if (result != Change::Rejected) {
            ap[n] = on ? v.mv : saved[n];
            r = on ? Rail{Supply::OwnedOn, uint16_t(v.mv + (op == wrongLevel ? 4 : 0)), v.mode}
                   : Rail{Supply::RestorableOff, 0};
        }
        return result;
    }
    Change wlanEn(bool high) {
        assert(s.sleepClockLive && s.perstLow && s.btOff);
        for (auto r : s.rail) assert(r.state == Supply::InheritedOn || r.state == Supply::OwnedOn);
        const Change result = record(high ? 'W' : 'w');
        if (result != Change::Rejected) s.gpio80 = high ? WlanPin::OwnedHigh : WlanPin::RestorableLow;
        return result;
    }
    uint64_t nowMs() const { return clock; }
    bool sleepMs(unsigned ms) {
        assert(ms == 100 && s.gpio80 == WlanPin::OwnedHigh);
        record('.');
        if (losePdc) s.pdcQuiescent = false;
        clock = wake;
        return sleepOk;
    }
};

static void denied(Board &b) {
    WlanPower<Board> p(b);
    assert(!p.start(db, sizeof db) && !b.leased && !b.used && p.phase() == PowerPhase::Idle);
}
static void guards() {
    using Flag = bool PowerSample::*;
    const Flag flags[] = {
        &PowerSample::nx729jA17_1107, &PowerSample::exclusive, &PowerSample::pdcQuiescent,
        &PowerSample::tcs0Available, &PowerSample::usbHealthy, &PowerSample::ufsHealthy,
        &PowerSample::btOff, &PowerSample::pcieIdle, &PowerSample::perstLow, &PowerSample::sleepClockLive,
    };
    for (auto f : flags) {
        Board b;
        b.s.*f = false;
        denied(b);
    }
    for (unsigned i = 0; i < 12; ++i) {
        Board b;
        b.s.rail[i].state = Supply::Unknown;
        denied(b);
        b.s.rail[i] = {Supply::InheritedOn, 1792};
        denied(b);
        b.s.rail[i].state = Supply::OwnedOn;
        denied(b);
        if (i == 0 || i == 2) continue;
        b.s.rail[i].state = Supply::RestorableOff;
        denied(b);
    }
    Board b;
    b.s.rail[3].mv = 950;  // 950 mV request rounds up to 952 on this PMIC
    denied(b);
    b.s.rail[3].mv = 948;
    denied(b);
    b.s.rail[3].mv = 988;
    denied(b);
    b.s.rail[3].mv = 952;
    b.s.gpio80 = WlanPin::OwnedHigh;
    denied(b);
    b.s.gpio80 = WlanPin::Unknown;
    denied(b);
    b.s.gpio80 = WlanPin::RestorableLow;
    b.s.s2gBase += 16;
    denied(b);
    Board bad;
    WlanPower<Board> p(bad);
    assert(!p.start(nullptr, sizeof db) && !p.start(db, sizeof db - 1));
    entry(0)[0] = 'x';
    denied(bad);
    fixture();
    put32(entry(4) + 16, 0x40004);
    denied(bad);
    fixture();
    put16(db + 56, 4);
    put16(db + 58, 24 * 15);
    put16(db + 62, 1);
    memcpy(entry(15), "other", 5);
    put32(entry(15) + 16, 0x140028);  // unknown alias of S2G mode
    denied(bad);
    assert(!bad.claims);
    fixture();
}

static void lifecycle() {
    const char *trace[] = {"ABW.wba", "BW.wb", "AW.wa", "W.w"};
    for (unsigned mask = 0; mask < 4; ++mask) {
        Board b;
        if (mask & 1) b.s.rail[0] = {Supply::InheritedOn, 1000};
        if (mask & 2) b.s.rail[2] = {Supply::InheritedOn, 980};
        b.s.rail[3].mv = 984;
        b.s.rail[5].mv = 2000;
        b.s.rail[10].mv = 920;
        WlanPower<Board> p(b), other(b);
        assert(!p.stop() && p.start(db, sizeof db) && p.phase() == PowerPhase::Powered && b.leased);
        assert(!p.start(db, sizeof db) && !other.start(db, sizeof db) && b.leased);
        assert(p.stop() && !p.stop() && p.phase() == PowerPhase::Idle && !b.leased);
        assert(!strcmp(b.trace, trace[mask]));
    }
}

static void held(Board &b, WlanPower<Board> &p, const char *trace) {
    assert(p.phase() == PowerPhase::Held && b.leased);
    assert(!p.stop() && !p.start(db, sizeof db) && b.claims == 1 && !strcmp(b.trace, trace));
}
static void faults() {
    const char *rolledBack[] = {"A", "ABa", "ABWba"};
    const char *partial[] = {"A", "AB", "ABW", "ABW.w", "ABW.wb", "ABW.wba"};
    for (unsigned i = 0; i < 6; ++i) {
        Board b;
        b.reject = "ABWwba"[i];
        WlanPower<Board> p(b);
        if (i < 3) {
            assert(!p.start(db, sizeof db) && !b.leased && !strcmp(b.trace, rolledBack[i]));
        } else {
            assert(p.start(db, sizeof db) && !p.stop());
            held(b, p, partial[i]);
        }
        Board timeout;
        timeout.uncertain = b.reject;
        WlanPower<Board> q(timeout);
        if (i < 3) assert(!q.start(db, sizeof db));
        else assert(q.start(db, sizeof db) && !q.stop());
        held(timeout, q, partial[i]);
    }
    for (unsigned i = 0; i < 3; ++i) {
        Board b;
        if (i == 0) b.wake = 599;
        if (i == 1) b.wake = 499;
        if (i == 2) b.sleepOk = false;
        WlanPower<Board> p(b);
        assert(!p.start(db, sizeof db) && !b.leased && !strcmp(b.trace, "ABW.wba"));
    }
    Board noRead;
    noRead.failRead = 1;
    denied(noRead);
    const char *lost[] = {"A", "AB", "ABW", "ABW.", "ABW.", "ABW.w", "ABW.wb", "ABW.wba"};
    for (unsigned i = 0; i < 8; ++i) {
        Board b;
        b.failRead = 2 + i;
        WlanPower<Board> p(b);
        if (i < 4) assert(!p.start(db, sizeof db));
        else assert(p.start(db, sizeof db) && !p.stop());
        held(b, p, lost[i]);
    }
    Board wrong;
    wrong.wrongLevel = 'B';
    WlanPower<Board> p(wrong);
    assert(!p.start(db, sizeof db));
    held(wrong, p, "AB");
    Board mode;
    WlanPower<Board> m(mode);
    assert(m.start(db, sizeof db));
    mode.s.rail[0].ownedMode = 0;
    assert(!m.stop());
    held(mode, m, "ABW.");
    Board rollback;
    rollback.reject = 'W';
    rollback.uncertain = 'b';
    WlanPower<Board> u(rollback);
    assert(!u.start(db, sizeof db));
    held(rollback, u, "ABWb");
    Board race;
    race.losePdc = true;
    WlanPower<Board> q(race);
    assert(!q.start(db, sizeof db));
    held(race, q, "ABW.");
    Board changed;
    WlanPower<Board> r(changed);
    assert(r.start(db, sizeof db));
    changed.s.rail[5].mv = 1912;  // in range, but another voter is active
    assert(!r.stop());
    held(changed, r, "ABW.");
}

int main() {
    fixture();
    guards();
    lifecycle();
    faults();
    return 0;
}
