// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic PMIC samples only. One tick is 10 ms unless a fault is injected.
#include "../package/NxKeyFilter.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned checks;
#define CHECK(expr) do { ++checks; if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
struct Trace {
    nxkeys::Filter filter;
    uint64_t now = 0;
    nxkeys::Result tick(unsigned raw, bool valid = true) {
        const auto result = filter.sample(raw, valid, now);
        now += 10;
        return result;
    }
    void expect(unsigned raw, unsigned ticks, unsigned mask = 0) {
        for (unsigned i = 0; i < ticks; ++i) {
            auto r = tick(raw);
            CHECK(!r.shortcut && r.mask == mask);
        }
    }
    void arm() { expect(0, 3); }
    void chord() {
        expect(12, 5);
        expect(0, 2);
        auto edge = tick(0);
        CHECK(edge.shortcut && !edge.mask);
        expect(0, 2);
    }
};

static void singles(unsigned key) {
    Trace s;
    s.arm();
    // Bounce and short taps, including taps which finish within the pairing window.
    s.expect(key, 2); s.expect(0, 3);
    s.expect(key, 3); s.expect(0, 2);
    s.expect(0, 1, key); s.expect(0, 1);
    s.expect(key, 14); s.expect(key, 40, key);
    s.expect(0, 2, key); s.expect(0, 2);
    // One unstable sample on the opposite key cannot cancel a real hold.
    s.expect(key, 14); s.expect(key, 1, key);
    s.expect(12, 1, key); s.expect(key, 2, key);
    // A held volume line cannot continue repeating forever.
    s.expect(key, 984, key);
    s.expect(key, 200); s.arm();
    s.chord();
}

static void pairs(unsigned first, unsigned last) {
    // Exhaust the boundaries of the start window, stable overlap and final
    // release deadline for either order of press and release.
    for (unsigned lead = 0; lead <= 14; ++lead)
        for (unsigned overlap = 3; overlap <= 72; ++overlap)
            for (unsigned tail = 0; tail <= 10; ++tail) {
                Trace s;
                s.arm();
                const unsigned end = lead + overlap + tail;
                const bool accept = lead <= 12 && overlap >= 4 && end <= 70;
                for (unsigned i = 0; i < end + 5; ++i) {
                    const unsigned raw = i < lead ? first : i < lead + overlap ? 12 : i < end ? last : 0;
                    const auto r = s.tick(raw);
                    CHECK(r.shortcut == (accept && i == end + 2));
                    if (lead <= 12) CHECK(r.mask == 0);
                }
            }
}

int main() {
    Trace boot;
    boot.expect(12, 90); boot.expect(0, 2); // not armed after 10 ms quiet
    boot.expect(8, 6); boot.expect(12, 6); boot.arm();
    boot.chord(); boot.chord();
    for (unsigned first = 4; first <= 8; first += 4) {
        singles(first);
        pairs(first, 4);
        pairs(first, 8);
    }
    Trace power;
    power.arm();
    power.expect(2, 2); power.expect(2, 1, 2);
    power.expect(0, 2, 2); power.expect(0, 50); // no 420 ms synthetic hold
    power.expect(12, 6); power.expect(14, 2); power.expect(14, 1, 2);
    power.expect(12, 2, 2); power.expect(12, 4); power.arm();
    power.expect(12, 6); power.expect(14, 1); power.expect(12, 7); power.arm();
    power.expect(2, 2); power.expect(2, 4, 2); power.expect(12, 2, 2);
    power.expect(12, 8); power.arm(); power.chord();

    Trace repress;
    repress.arm(); repress.expect(12, 7); repress.expect(4, 3);
    repress.expect(12, 7); repress.arm(); repress.chord();
    for (unsigned fault = 0; fault < 4; ++fault) {
        Trace s;
        s.arm(); s.expect(12, 8);
        if (fault == 0) s.now -= 30;
        if (fault == 1) s.now += 100;
        auto r = s.tick(fault == 2 ? 0xff : 12, fault != 3);
        CHECK(!r.mask && !r.shortcut);
        s.expect(12, 5); s.arm(); s.chord();
    }
    // Losing a sample while a volume was already sent releases it immediately.
    Trace lost;
    lost.arm(); lost.expect(8, 14); lost.expect(8, 1, 8);
    const auto released = lost.tick(8, false);
    CHECK(!released.mask && !released.shortcut);
    lost.expect(8, 100); lost.arm(); lost.chord();
    printf("PASS NX729J button filter: %u checks\n", checks);
}
