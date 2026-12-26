// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxWcnS4g.h"
#include <assert.h>
#include <string.h>

using nx_wcn::S4g;

// Only the request (0x0518), STATUS, EN_CTL and type are from Wire.
// VSET_VALID, APID and fault injections are synthetic.
struct Fixture {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    br_arbiter arb{core, cnfg, 0};
    int id = 767, calls = 0, change = -1, error = 0, remap = 0;
    uint8_t flip = 0;
    uint8_t regs[0x47]{};
    unsigned bit3 = 0;
    uint32_t &page(int i) { return core[BR_APID_MAP / 4 + i]; }
    void levels(unsigned request, unsigned applied) {
        regs[0x40] = request & 255;
        regs[0x41] = request >> 8;
        regs[0x42] = applied & 255;
        regs[0x43] = applied >> 8;
    }
    Fixture() {
        core[0] = 0x70000001;
        core[1] = 768;
        page(id) = 0x106a400;
        cnfg[id] = 2; // no EE0 write ownership
        page(768) = page(id); // out of range, must be ignored
        regs[4] = 0x1c;
        regs[5] = 0x11;
        regs[8] = 0x87;
        regs[0x46] = 0x80;
        levels(1304, 1304);
    }
    S4g run() {
        return nx_wcn::readS4g(arb, [&](int apid, uint8_t reg, uint8_t *dst) {
            constexpr uint8_t order[] = {4, 5, 8, 0x46, 0x40, 0x41, 0x42, 0x43, 8, 0x46, 4, 5};
            const int i = calls++;
            assert(i < 24 && apid == id && dst && reg == order[i % 12]);
            *dst = regs[reg];
            if (reg == 8 && (bit3 & (1u << (i / 6)))) *dst ^= 8;
            if (i != change) return 0;
            *dst ^= flip;
            switch (remap) {
                case 1: page(id) ^= 1u << 24; break;
                case 2: cnfg[id] ^= 2; break;
                case 3: ++core[1]; break;
                case 4: page(32) = page(id); cnfg[32] = 1; break;
                case 5: page(id) = 0x6a700; break;
            }
            return error;
        });
    }
    void reject(int state, int count = -1) {
        const auto r = run();
        assert(r.state == state && !r.requested && !r.applied);
        if (count >= 0) assert(calls == count);
    }
};

static void routing() {
    const Fixture pristine;
    Fixture f;
    const auto s = f.run();
    assert(f.calls == 24 && s.state == S4g::Stable && s.kind == 0x1c11);
    assert(s.status == 0x87878787 && s.enable == 0x80 && s.requested == 1304 && s.applied == 1304);
    assert(!memcmp(f.core, pristine.core, sizeof f.core) && !memcmp(f.cnfg, pristine.cnfg, sizeof f.cnfg));
    for (int i = 0; i < 10; ++i) {
        Fixture a;
        switch (i) {
            case 0: a.arb.ee = 1; break;
            case 1: a.arb.core = nullptr; break;
            case 2: a.arb.cnfg = nullptr; break;
            case 3: --a.core[0]; break;
            case 4: --a.core[1]; break;
            case 5: a.page(767) = 0x4a400; break;
            case 6: a.page(767) = 0x6a700; break;
            case 7: a.page(0) = a.page(767); a.cnfg[0] = 3; break;
            case 8: a.page(0) = a.page(767); a.cnfg[767] = 0; break;
            case 9: a.cnfg[767] = UINT32_MAX; break;
        }
        a.reject(i < 5 ? S4g::Layout : S4g::Channel, 0);
    }
    Fixture local;
    local.page(0) = local.page(767);
    local.id = 0; // prefer the sole EE0 mapping
    assert(local.run().state == S4g::Stable);
}

static void faults() {
    for (unsigned i = 0; i < 256; ++i) {
        if (i == 0x11) continue;
        Fixture a;
        a.regs[5] = i;
        const auto r = a.run();
        assert(r.state == S4g::Type && r.kind == (0x1c00 | i) && a.calls == 2);
        assert(!r.status && !r.enable && !r.requested && !r.applied);
    }
    constexpr int errors[] = {1, 2, -1};
    for (int i = 0; i < 24; ++i) {
        for (int rc : errors) {
            Fixture a;
            a.change = i;
            a.error = rc;
            a.reject(rc == 1 ? S4g::TimedOut : S4g::ReadError, i + 1);
        }
        for (int mutation = 1; mutation <= 5; ++mutation) {
            Fixture a;
            a.change = i;
            a.remap = mutation;
            a.reject(S4g::Unstable, mutation == 4 ? 24 : i + 1);
        }
        Fixture a;
        a.change = i;
        a.flip = 1;
        if (i < 2) a.reject(S4g::Type, 2);
        else if (i % 6 == 3) a.reject(S4g::NotReady, i + 1);
        else a.reject(S4g::Unstable);
    }
}

static void samples() {
    for (unsigned mask = 0; mask < 16; ++mask) {
        Fixture a;
        a.bit3 = mask;
        const auto s = a.run();
        assert(a.calls == 24 && s.enable == 0x80 && s.requested == 1304 && s.applied == 1304);
        assert(s.state == (mask == 0 || mask == 15 ? S4g::Stable : S4g::Bit3));
        for (unsigned i = 0; i < 4; ++i)
            assert(((s.status >> (8 * i)) & 255) == ((mask >> i & 1) ? 0x8f : 0x87));
    }
    for (int i = 0; i < 4; ++i) {
        for (unsigned bit = 1; bit <= 128; bit *= 2) {
            Fixture en;
            en.change = i * 6 + 3;
            en.flip = bit;
            en.reject(S4g::NotReady, en.change + 1);
            if (bit == 8) continue;
            Fixture st;
            st.change = i * 6 + 2;
            st.flip = bit;
            st.reject(bit >= 32 ? S4g::NotReady : S4g::Unstable);
        }
    }
    for (unsigned mv = 1196; mv <= 1356; ++mv) {
        Fixture a;
        a.levels(mv, mv);
        if (mv < 1200 || mv > 1352 || mv % 4) a.reject(S4g::Range, 24);
        else {
            const auto s = a.run();
            assert(s.state == S4g::Stable && s.requested == mv && s.applied == mv);
        }
    }
    constexpr unsigned bad[] = {0, 0x1805, 0xffff, 1350};
    for (unsigned mv : bad) {
        Fixture request, applied;
        request.levels(mv, 1304);
        applied.levels(1304, mv);
        request.reject(S4g::Range);
        applied.reject(S4g::Range);
    }
    Fixture changed;
    changed.levels(1304, 1352);
    changed.bit3 = 2;
    const auto r = changed.run();
    assert(r.state == S4g::Mismatch && r.requested == 1304 && r.applied == 1352);
    assert(r.status == 0x87878f87 && r.enable == 0x80);
}

int main() {
    routing();
    faults();
    samples();
    return 0;
}
