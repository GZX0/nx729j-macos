// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbDualSession.h"
#include <assert.h>

namespace {
using nx_usb::Vbus;
constexpr uint64_t token = UINT64_C(0x100000007);
constexpr uint64_t high = 0xa6f8810, super = 0xa6f8830;
struct Bus {
    unsigned writes = 0, calls = 0, fail = 0, damaged = 0, bits = 0, lost = 0;
    bool ones = false, error = false, ready = true;
    uint32_t hs = 0x10000000, ss = 0, gen = 4, cfg = 4;
    uint32_t cap = 0x10420086, dev = 0xf00000, status = 0xd24a74;
    uint32_t role = 0x102001, mode = 0x7e800000;
    Vbus cable = Vbus::Present;
    bool check() {
        assert(!error);
        if (++calls != fail) return true;
        error = true;
        return false;
    }
    bool peripheralHeld(uint64_t id) {
        assert(id == token);
        return !error && check();
    }
    bool dualPeripheralReady(uint64_t id) {
        assert(id == token);
        return check() && ready;
    }
    Vbus physicalVbus(uint64_t id) {
        assert(id == token);
        return check() ? cable : Vbus::Unknown;
    }
    bool readPhysical(uint64_t pa, uint32_t &v) {
        if (!check()) { v = UINT32_MAX; return ones; }
        if (pa >= 0xa60c700 && pa <= 0xa60c70c)
            assert((role & 0x3800) == 0x2000 && !(mode & 3));
        switch (pa) {
        case 0xa60c120: v = 0x33313130; break;
        case 0xa60c140: v = 0x4020400a; break;
        case 0xa60c14c: v = cap; break;
        case 0xa60c110: v = role; break;
        case 0xa60c118: v = mode; break;
        case 0xa60c704: v = dev; break;
        case 0xa60c70c: v = status; break;
        case 0xa60c700: v = cfg; break;
        case 0xa6f8808: v = gen; break;
        case high: v = hs; break;
        case super: v = ss; break;
        default: assert(false);
        }
        return true;
    }
    bool writeDualScratch(uint64_t pa, uint32_t v) {
        constexpr uint32_t values[] = {0x10100000, 0x1000000, 0x10000000, 0};
        assert(writes < 4 && pa == (writes & 1 ? super : high) && v == values[writes]);
        assert(!(cfg & 7) && !(dev >> 30) && (status & 0xc20000) == 0xc20000);
        assert(cable == Vbus::Present || (cable == Vbus::Absent && writes >= 2));
        uint32_t &word = pa == high ? hs : ss;
        assert((word ^ v) == (pa == high ? 0x100000u : 0x1000000u));
        word = v;
        if (++writes == damaged) word ^= bits;
        if (writes == lost) cable = Vbus::Unknown;
        return check();
    }
};
using Session = nx_usb::DualSession<Bus>;
enum class Phase { Probe, Open, Close };

void prepare(Bus &b, Session &s, Phase p) {
    if (p != Phase::Probe) {
        assert(s.eligible(token) && s.eligible(token) && !b.writes);
        b.cfg = 0x200000;
    }
    if (p == Phase::Close) {
        assert(s.begin(token) && b.writes == 2 && s.active());
        b.cfg |= 7u << 3;
    }
    b.calls = 0;
}
bool run(Session &s, Phase p, uint64_t id = token) {
    if (p == Phase::Probe) return s.eligible(id);
    return p == Phase::Open ? s.begin(id) : s.restore(id);
}
void terminal(const Bus &b, Session &s) {
    assert(!s.active() && s.retained() == bool(b.writes));
    const auto n = b.calls;
    assert(!s.eligible(token) && !s.begin(token) && !s.restore(token) && b.calls == n);
}
void inject(Phase p, bool ones) {
    for (unsigned n = 1; n < 512; ++n) {
        Bus b;
        Session s(b);
        prepare(b, s, p);
        b.fail = n;
        b.ones = ones;
        const bool ok = run(s, p);
        if (!b.error) { assert(ok && b.calls == n - 1); return; }
        assert(!ok);
        terminal(b, s);
    }
    assert(false);
}
void reject(Phase p) {
    for (unsigned i = 0; i < 14; ++i) {
        Bus b;
        Session s(b);
        prepare(b, s, p);
        const auto n = b.writes;
        auto id = token;
        switch (i) {
        case 0: id = p == Phase::Probe ? 0 : 7; break;
        case 1: b.cable = Vbus::Unknown; break;
        case 2: b.ready = false; break;
        case 3: b.cap ^= 2; break;
        case 4: b.gen ^= 1; break;
        case 5: b.mode |= 1; break;
        case 6: b.role ^= 0x3000; break;
        case 7: b.dev |= 1u << 31; break;
        case 8: b.status ^= 1u << 22; break;
        case 9: b.hs ^= 0x100000; break;
        case 10: b.ss ^= 0x1000000; break;
        case 11: b.hs ^= 0x10000000; break;
        case 12: if (p == Phase::Close) b.cfg |= 4; else b.cable = Vbus::Absent; break;
        case 13: if (p == Phase::Open) b.cfg |= 8; else b.ss ^= 1; break;
        }
        assert(!run(s, p, id) && b.writes == n);
        terminal(b, s);
    }
}
void corruption() {
    for (unsigned n = 1; n <= 4; ++n) {
        for (unsigned i = 0; i <= 32; ++i) {
            Bus b;
            Session s(b);
            const auto p = n <= 2 ? Phase::Open : Phase::Close;
            prepare(b, s, p);
            if (i == 32) b.lost = n;
            else { b.damaged = n; b.bits = 1u << i; }
            assert(!run(s, p) && b.writes == n);
            terminal(b, s);
        }
    }
}
} // namespace

int main() {
    constexpr Phase phases[] = {Phase::Probe, Phase::Open, Phase::Close};
    for (auto p : phases) {
        reject(p);
        inject(p, true);
        inject(p, false);
    }
    corruption();
    for (int i = 0; i < 2; ++i) {
        Bus b;
        Session s(b);
        assert(!s.begin(token) && !s.restore(token) && !b.calls);
        prepare(b, s, Phase::Close);
        assert(!s.begin(token) && !s.eligible(token) && !b.calls);
        if (i) b.cable = Vbus::Absent;
        assert(s.restore(token) && !s.retained() && !s.active() && !s.restore(token));
        assert(b.writes == 4 && !b.ss && b.hs == 0x10000000);
    }
    return 0;
}
