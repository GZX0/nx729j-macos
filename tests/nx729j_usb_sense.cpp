// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbSense.h"
#include <assert.h>
#include <string.h>

using namespace nx_usb;
using P = PortSignal;
static_assert(sizeof(Sense) == 7 * sizeof(uint32_t), "keep seven-word Type-C ABI");

// Synthetic APIDs and status bytes. No NX729J Type-C
// dump is assumed here. The model only accepts the specific read order.
struct Fixture {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    br_arbiter a{core, cnfg, 0};
    uint8_t bytes[8]{0x51, 0x47, 2, 0xae, 0x29, 8, 0x23, 0x29};
    int change = -1, error = 0, remap = 0, calls = 0;

    uint32_t &page(int id) { return core[BR_APID_MAP / 4 + id]; }
    Fixture() {
        core[0] = 0x70000001;
        core[BR_FEATURES / 4] = 768;
        page(0) = 0x170100;
        page(767) = 0x1072b00;
    }
    Sense sample(SenseMismatch *why = nullptr) {
        return sensePort(a, [&](int id, uint8_t offset, uint8_t *value) {
            constexpr unsigned offsets[] = {4, 5, 4, 5, 0x0b, 6, 0x0a, 0x0b};
            const int i = calls % 8;
            assert(calls < 16 && id == (i < 2 ? 0 : 767) && offset == offsets[i]);
            *value = bytes[i];
            if (calls++ != change) return 0;
            if (error) return error;
            switch (remap) {
                case 0: *value ^= 1; break;
                case 1: page(id) ^= 1u << 24; break;
                case 2: cnfg[id] ^= 1; break;
                case 3: core[0] = 0; break;
                case 4: page(103) = page(id); break;
                case 5: --core[BR_FEATURES / 4]; break;
            }
            return 0;
        }, nullptr, nullptr, why);
    }
    void reject(int state, int reads = -1) {
        const auto s = sample();
        assert(s.state == state && (reads < 0 || calls == reads));
        assert(!s.sink && !s.sm && !s.misc && portSignal(s) == P::Unknown);
    }
};

static void mismatch() {
    struct Mutation { int step, mutation, count; const char *field; uint32_t first, second; };
    constexpr Mutation cases[] = {
        {4, 0, 8, "misc-end1", 0x28, 0x29}, {7, 0, 8, "misc-end1", 0x29, 0x28},
        {8, 0, 10, "model", 0x5147, 0x5047}, {11, 0, 12, "kind", 0x2ae, 0x2af},
        {12, 0, 13, "misc", 0x29, 0x28}, {13, 0, 14, "rp", 8, 9},
        {14, 0, 15, "sm", 0x23, 0x22}, {15, 0, 16, "misc-end2", 0x29, 0x28},
        {0, 1, 1, "rev-map", 0x170100, 0x1170100}, {15, 1, 16, "port-map", 0x1072b00, 0x72b00},
        {0, 2, 1, "rev-owner", 0, 1}, {3, 2, 4, "port-owner", 0, 1},
        {6, 3, 7, "version", 0x70000001, 0}, {5, 5, 6, "apids", 768, 767},
        {1, 4, 16, "rev-apid", 0, uint32_t(-2)}, {12, 4, 16, "port-apid", 767, uint32_t(-2)}
    };
    SenseMismatch why{};
    for (const auto &m : cases) {
        Fixture traced, plain;
        traced.change = plain.change = m.step;
        traced.remap = plain.remap = m.mutation;
        const auto s = traced.sample(&why);
        plain.reject(-7, m.count);
        assert(s.state == -7 && traced.calls == m.count && portSignal(s) == P::Unknown);
        assert(!s.sink && !s.sm && !s.misc && why.field && !strcmp(why.field, m.field));
        assert(why.before == m.first && why.after == m.second);
        const bool sm = !strcmp(m.field, "sm");
        assert(why.smPair == sm && why.miscEnd1 == (sm ? 0x29 : 0) && why.miscStart2 == why.miscEnd1);
    }
    for (int rc = 0; rc <= 2; ++rc) {
        Fixture f;
        if (rc) { f.change = 14; f.error = rc; }
        why = {"stale", 1, 2, true, 0x82, 0x82};
        const auto s = f.sample(&why);
        assert(s.state == (rc ? (rc == 1 ? -3 : -4) : 2));
        assert(!why.field && !why.before && !why.after);
        assert(!why.smPair && !why.miscEnd1 && !why.miscStart2);
    }
}

static void channels() {
    for (int i = 0; i < 9; ++i) {
        Fixture f;
        switch (i) {
            case 0: f.a.ee = 1; break;
            case 1: f.a.core = nullptr; break;
            case 2: f.a.cnfg = nullptr; break;
            case 3: ++f.core[0]; break;
            case 4: --f.core[BR_FEATURES / 4]; break;
            case 5: f.page(0) = 0; break;
            case 6: f.page(767) = 0x62b00; break;
            case 7: f.page(1) = f.page(767); break; // multiple EE0 owners
            case 8: f.page(1) = f.page(0); f.cnfg[0] = 3; f.cnfg[1] = 2; break;
        }
        f.reject(i < 5 ? -1 : -2, 0);
    }
    for (unsigned mask = 0; mask < 4; ++mask) {
        Fixture f;
        // Sole foreign APID or unique local owner among multiple APIDs.
        if (mask & 1) { f.page(1) = f.page(0); f.cnfg[1] = 1; }
        else f.cnfg[0] = 2;
        if (mask & 2) { f.page(2) = f.page(767); f.cnfg[2] = 2; }
        else f.cnfg[767] = 3;
        const auto s = f.sample();
        assert(f.calls == 16 && s.state == 2 && s.owner == mask);
        assert(s.model == 0x5147 && s.kind == 0x02ae);
        assert(s.sink == 8 && s.sm == 0x23 && s.misc == 0x29);
        assert(portSignal(s) == P::Sink5V);
    }
}

static void failures() {
    for (int i = 0; i < 16; ++i) {
        for (int rc = 1; rc <= 2; ++rc) {
            Fixture f;
            f.change = i;
            f.error = rc;
            f.reject(rc == 1 ? -3 : -4, i + 1);
        }
        for (int mutation = 0; mutation <= 4; ++mutation) {
            Fixture f;
            f.change = i;
            f.remap = mutation;
            if (!mutation && i < 2) f.reject(-5, 2);
            else if (!mutation && i < 4) f.reject(-6, 4);
            else f.reject(-7);
        }
    }
    constexpr unsigned invalid[] = {0x0200, 0x02ff, 0x02ee, 0x02ac, 0x02ad, 0x02af, 0x0285, 0x10ae};
    for (auto kind : invalid) {
        Fixture f;
        f.bytes[2] = kind >> 8;
        f.bytes[3] = kind;
        auto s = f.sample();
        assert(f.calls == 4 && s.state == -6 && s.model == 0x5147 && s.kind == kind);
        assert(portSignal(s) == P::Unknown);
    }
}

static void signals() {
    const Sense sink{2, 0x5147, 0x02ae, 0, 4, 0x20, 0x2b};
    const Sense empty{2, 0x5147, 0x02ae, 3, 0, 0xc0, 0};
    for (unsigned b = 0; b <= 256; ++b) {
        auto x = sink, y = empty;
        x.kind = y.kind = 0x0200 + b;
        assert(portSignal(x) == (b == 0xae ? P::Sink5V : P::Unknown));
        assert(portSignal(y) == (b == 0xae ? P::Safe0V : P::Unknown));
        x = sink; y = empty;
        x.misc = y.misc = b;
        const bool normal = b == 0x29 || b == 0x2b || b == 0xa9 || b == 0xab;
        assert(portSignal(x) == (normal ? P::Sink5V : P::Unknown));
        assert(portSignal(y) == (b == 0 ? P::Safe0V : P::Unknown));
        x = sink; y = empty;
        x.sink = y.sink = b;
        assert(portSignal(x) == (b == 2 || b == 4 || b == 8 ? P::Sink5V : P::Unknown));
        assert(portSignal(y) == (b == 0 ? P::Safe0V : P::Unknown));
        x = sink; y = empty;
        x.sm = y.sm = b;
        assert(portSignal(x) == ((b > 0 && b < 0x40) ? P::Sink5V : P::Unknown));
        assert(portSignal(y) == (b >= 192 && b < 224 ? P::Safe0V : P::Unknown));
    }
    for (int i = -7; i <= 3; ++i) {
        auto x = sink;
        x.state = i;
        assert(portSignal(x) == (i == 2 ? P::Sink5V : P::Unknown));
    }
    auto x = sink;
    x.model = 0x5146;
    assert(portSignal(x) == P::Unknown);
    x = sink;
    x.kind = 0x02ee;
    assert(portSignal(x) == P::Unknown);
    x = sink;
    x.misc = 0xa9;
    x.sm = 0x19;
    assert(portSignal(x) == P::Sink5V);
    x = sink;
    x.misc = 0x39;  // VBUS error
    assert(portSignal(x) == P::Unknown);
    x.misc = 0xad;  // VCONN overcurrent despite apparent VBUS and Rp
    assert(portSignal(x) == P::Unknown);
    x.misc = 0x129;
    assert(portSignal(x) == P::Unknown);
    x = sink;
    x.sm = 0x40;  // VSAFE0V
    assert(portSignal(x) == P::Unknown);
    x = sink;
    x.sm = 0x80;  // USBIN_LT_LV
    assert(portSignal(x) == P::Unknown);
    x = sink;
    x.sm |= 0x100;
    assert(portSignal(x) == P::Unknown);
}

int main() {
    channels();
    failures();
    mismatch();
    signals();
    return 0;
}
