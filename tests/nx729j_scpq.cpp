// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic Kohala SPMI observer. No SPMI writer or device access.
#include "NxScpq.h"
#include "NxUsbObserver.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

uint32_t nx_usb::ObserverGuard::state = 0;

namespace {
using nx_scpq::Snapshot;
bool is(const char *actual, const char *expected) { return actual && !strcmp(actual, expected); }

void rejected(const Snapshot &s) {
    assert(s.state < 0);
    assert(!s.chgr && !s.en && !s.ibat && !s.dcdc && !s.usb);
    assert(is(s.phase(), "unknown") && is(s.path(), "unknown"));
}

constexpr unsigned pages[] = {0x701, 0x726, 0x727, 0x729};
constexpr int ids[] = {117, 767, 0, 603}; // both ends of EE0's APID map
struct Access { unsigned page; uint8_t reg, value; };
// A strict allowlist in wire order. No status until all identities pass.
// In particular 0x2910 is the real-time IRQ register, not a latch or clear.
constexpr Access pass[] = {
    {0, 4, 0x51}, {0, 5, 0x47}, {1, 4, 2}, {1, 5, 0xa9},
    {2, 4, 2}, {2, 5, 0xaa}, {3, 4, 2}, {3, 5, 0xac},
    {1, 6, 0x83}, {1, 7, 0x10}, {1, 0x0a, 0x04}, {2, 0x0b, 0xe2}, {3, 0x10, 0x01}
};
constexpr unsigned count = sizeof pass / sizeof *pass;
constexpr unsigned total = 2 * count;

struct Bus {
    uint32_t core[0x3000 / 4]{}, cfg[0x4000 / 4]{};
    br_arbiter arb{core, cfg, 0};
    unsigned calls = 0;
    uint8_t values[total]{};
    unsigned errorAt = total, changeAfter = 0, changedPage = 0;
    bool changeOwner = false;
    int error = 2;

    Bus() {
        core[0] = 0x70000001;
        core[BR_FEATURES / 4] = 768;
        for (unsigned i = 0; i < 4; ++i) map(i) = pages[i] << 8;
        for (unsigned i = 0; i < total; ++i) values[i] = pass[i % count].value;
    }
    uint32_t &map(unsigned i) { return core[BR_APID_MAP / 4 + ids[i]]; }
    Snapshot run() {
        calls = 0;
        return nx_scpq::sample(arb, [&](int apid, uint8_t reg, uint8_t *out) {
            nx_usb::ObserverGuard concurrent;
            assert(!concurrent.ready());
            assert(calls < total && out);
            const unsigned i = calls++;
            const auto &expected = pass[i % count];
            assert(apid == ids[expected.page] && reg == expected.reg);
            if (i == errorAt) return error;
            *out = values[i];
            if (calls == changeAfter) {
                if (changeOwner) cfg[BR_CNFG_OWNER / 4 + ids[changedPage]] ^= 1;
                else map(changedPage) ^= 1u << 8;
            }
            return 0;
        });
    }
};

void capture() {
    Bus bus;
    {
        nx_usb::ObserverGuard busy;
        assert(busy.ready());
        rejected(bus.run());
        assert(!bus.calls);
    }
    const auto s = bus.run();
    assert(s.state == 2 && bus.calls == total);
    assert(s.chgr == 0x83 && s.en == 0x10 && s.ibat == 4 && s.dcdc == 0xe2 && s.usb == 1);
    assert(is(s.phase(), "fullon") && is(s.path(), "usb"));
    char text[128]{};
    assert(s.format(text, sizeof text, snprintf) > 0);
    assert(is(text, "SCPQ st=2 phase=fullon path=usb chgr=83 en=10 ibat=04 dcdc=e2 usb=01"));
    assert(s.format(text, 10, snprintf) < 0 && !text[0]);
    assert(s.format(nullptr, 0, snprintf) < 0);
    for (unsigned i = 8; i < count; ++i)
        bus.values[i] = bus.values[i + count] = i == 11 ? 1 : 0;
    const auto b = bus.run();
    assert(b.state == 2 && bus.calls == total);
    assert(is(b.phase(), "inhibit") && is(b.path(), "battery"));
    bus.errorAt = 11;
    const auto e = bus.run();
    assert(e.format(text, sizeof text, snprintf) > 0);
    assert(is(text, "SCPQ st=-4 page=727 reg=0b"));
}

void topology() {
    for (unsigned i = 0; i < 6; ++i) {
        Bus bus;
        switch (i) {
            case 0: bus.arb.ee = 1; break;
            case 1: bus.arb.core = nullptr; break;
            case 2: bus.arb.cnfg = nullptr; break;
            case 3: bus.core[0] ^= 1; break;
            case 4: bus.core[BR_FEATURES / 4] = 767; break;
            case 5: bus.core[BR_FEATURES / 4] = 769; break;
        }
        rejected(bus.run());
        assert(!bus.calls);
    }
    for (unsigned p = 0; p < 4; ++p) {
        Bus missing;
        missing.map(p) = 0;
        rejected(missing.run());
        assert(missing.calls <= 8);
        Bus ambiguous;
        ambiguous.core[BR_APID_MAP / 4 + 77] = ambiguous.map(p);
        rejected(ambiguous.run());
        assert(ambiguous.calls <= 8);
        for (unsigned where = count; where <= total; where += count) {
            for (int owner = 0; owner <= 1; ++owner) {
                Bus changed;
                changed.changedPage = p;
                changed.changeAfter = where;
                changed.changeOwner = owner != 0;
                rejected(changed.run());
                assert(changed.calls >= where);
            }
        }
    }
}

void faults() {
    for (unsigned i = 0; i < total; ++i) {
        Bus failed;
        failed.errorAt = i;
        rejected(failed.run());
        assert(failed.calls == i + 1);
        Bus different;
        different.values[i] ^= 1;
        rejected(different.run());
        if (i % count < 8) assert(different.calls <= i - i % count + 8);
        // Both rounds agree on an invalid byte. Comparison alone cannot
        // distinguish a floating bus or a different charger family.
        if (i < count) {
            Bus invalid;
            const uint8_t v = i < 8 ? uint8_t(invalid.values[i] ^ 1) : uint8_t(0xff);
            invalid.values[i] = invalid.values[i + count] = v;
            rejected(invalid.run());
            if (i < 8) assert(invalid.calls <= 8);
        }
    }
}

void decode() {
    constexpr const char *phases[] = {
        "inhibit", "trickle", "precharge", "fullon", "taper", "termination", "pause", "disabled"
    };
    Snapshot s{};
    s.state = 2;
    for (unsigned chg = 0; chg < 255; ++chg) {
        s.chgr = uint8_t(chg);
        // On PK bit 3 is an overcurrent error, not a ninth charging state.
        assert(is(s.phase(), chg & 0x38 ? "fault" : chg & 0x40 ? "unknown" : phases[chg & 7]));
    }
    for (unsigned valid = 0; valid < 2; ++valid) {
        s.chgr = valid ? 0x83 : 0;
        for (unsigned d = 0; d < 255; ++d) {
            s.dcdc = uint8_t(d);
            for (unsigned u = 0; u < 255; ++u) {
                s.usb = uint8_t(u);
                const bool usb = valid && (d == 0xe2 || d == 0xe6) && (u & 15) == 1;
                const bool battery = !valid && (d == 1 || d == 5 || d == 9 || d == 13) &&
                    ((u & 31) == 0 || (u & 31) == 4);
                assert(is(s.path(), usb ? "usb" : battery ? "battery" : "unknown"));
            }
        }
    }
    // NX729J PC -> unplugged -> PC observations. Disabled doesn't imply
    // anything about the path. UV alone cannot choose a power source.
    nx_scpq::InputCache input;
    assert(input.read(0) == -1);
    s.chgr = 7; s.dcdc = 1; s.usb = 0;
    input.update(s, 10); assert(input.read(10) == 0);
    s.usb = 0x10;
    input.update(s, 11); assert(input.read(11) == -1);
    for (int i=0; i<3; ++i) {
        Bus wire;
        const uint8_t pc[] = {0x87,0,5,0xe2,0x11}, unplugged[] = {7,0x20,5,1,4};
        for (unsigned j=0;j<5;++j)
            wire.values[8+j] = wire.values[8+j+count] = (i==1 ? unplugged : pc)[j];
        auto seen = wire.run();
        assert(is(seen.phase(), "disabled") && is(seen.path(), i==1 ? "battery" : "usb"));
        const uint64_t t = (1ull << 34) + i * 5000;
        input.update(seen, t);
        assert(input.read(t-1) == -1 && input.read(t) == (i != 1));
        assert(input.read(t+3999) == (i != 1) && input.read(t+4000) == -1);
        input.update({}, t+1);
        assert(input.read(t+1) == -1);
        input.update(seen, t);
        input.clear();
        assert(input.read(t) == -1);
        input.update(seen, UINT64_MAX);
        assert(input.read(UINT64_MAX) == -1);
        seen.usb = 0xff;
        input.update(seen, t);
        assert(input.read(t) == -1);
    }
    s.state = -1;
    s.chgr = 0x83;
    s.dcdc = 0xe2;
    s.usb = 1;
    assert(is(s.phase(), "unknown") && is(s.path(), "unknown"));
}

// A timed-out operation may complete later. The lease must stay retired.
void timeoutLast() {
    Bus bus;
    bus.errorAt = total - 1;
    bus.error = 1;
    rejected(bus.run());
    assert(bus.calls == total);
    Bus fresh;
    rejected(fresh.run());
    assert(!fresh.calls);
    nx_usb::ObserverGuard other;
    assert(!other.ready());
}
} // namespace

int main() {
    capture();
    topology();
    faults();
    decode();
    timeoutLast();
    return 0;
}
