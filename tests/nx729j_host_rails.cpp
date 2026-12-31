// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic SPMI observer. No hardware access, no firmware or power votes.
#include "NxHostRails.h"
#include <assert.h>
#include <string.h>

namespace {
using nx_usb::hostrails::Report;
constexpr unsigned ppid[] = {0x6aa, 0x1cf, 0x4c1, 0x4c3, 0x1c5};
constexpr unsigned mv[] = {1856, 1800, 896, 1200, 3104};
// L5B 04b3 and all VSET_VALID/status bytes are simulated.
constexpr unsigned kind[] = {0x1c11, 0x04ae, 0x04ad, 0x04ad, 0x04b3};
constexpr unsigned order[] = {0, 1, 2, 3, 4, 4, 3, 2, 1, 0};
constexpr uint8_t offsets[] = {4, 5, 8, 0x46, 0x40, 0x41, 0x42, 0x43, 8, 0x46, 4, 5};
struct Fixture {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    br_arbiter arb{core, cnfg, 0};
    int apid[5] = {767, 8, 0, 124, 512};
    uint8_t regs[5][0x47]{};
    unsigned calls = 0, fault = 120, remap = 0;
    int error = 0;
    uint8_t flip = 0;
    uint32_t &map(int id) { return core[BR_APID_MAP / 4 + id]; }
    void set(unsigned i, unsigned req, unsigned valid) {
        auto *r = regs[i];
        r[0x40] = uint8_t(req); r[0x41] = uint8_t(req >> 8);
        r[0x42] = uint8_t(valid); r[0x43] = uint8_t(valid >> 8);
    }
    Fixture() {
        core[0] = 0x70000001;
        core[1] = 768;
        for (unsigned i = 0; i < 5; ++i) {
            map(apid[i]) = 0x1000000 | (ppid[i] << 8);
            cnfg[apid[i]] = 2;
            regs[i][4] = uint8_t(kind[i] >> 8);
            regs[i][5] = uint8_t(kind[i]);
            regs[i][8] = i ? 0x80 : 0x87;
            regs[i][0x46] = 0x80;
            set(i, mv[i], mv[i]);
        }
        map(768) = map(767);
    }
    Report run() {
        calls = 0;
        return nx_usb::hostrails::inspect(arb, [&](int id, uint8_t reg, uint8_t *out) {
            const unsigned n = calls++;
            assert(n < 120 && reg == offsets[n % 12] && out);
            const unsigned i = order[n / 12];
            assert(id == apid[i] && ((map(id) >> 8) & 0xfff) == ppid[i]);
            *out = regs[i][reg];
            if (n != fault) return 0;
            *out ^= flip;
            if (remap == 1) map(id) ^= 1u << 24;
            if (remap == 2) cnfg[id] ^= 1;
            if (remap == 3) --core[1];
            if (remap == 4) map(apid[(i + 1) % 5]) ^= 1u << 8;
            if (remap == 5) { map(44) = map(id); cnfg[44] = 1; }
            return error;
        });
    }
    void reject(int state, unsigned page, unsigned n) {
        const auto r = run();
        assert(!r.ready() && r.state == state && r.page == page && calls == n);
    }
};

void routing() {
    assert(!Report{}.ready());
    Fixture f, baseline;
    const auto r = f.run();
    assert(r.ready() && r.state == Report::Stable && !r.page && f.calls == 120);
    assert(!memcmp(f.core, baseline.core, sizeof f.core) &&
           !memcmp(f.cnfg, baseline.cnfg, sizeof f.cnfg) &&
           !memcmp(f.regs, baseline.regs, sizeof f.regs));
    for (unsigned i = 0; i < 5; ++i) {
        const auto &v = r.rail[i];
        assert(v.kind == kind[i] && v.requested == mv[i] && v.applied == mv[i]);
        assert(v.enable == 0x80 && v.status == (i ? 0x80808080 : 0x87878787));
        Fixture bad;
        if (i == 0) bad.arb.ee = 1;
        if (i == 1) bad.arb.core = nullptr;
        if (i == 2) bad.arb.cnfg = nullptr;
        if (i == 3) ++bad.core[0];
        if (i == 4) ++bad.core[1];
        bad.reject(Report::Layout, 0, 0);
        Fixture absent, invalid, duplicate;
        absent.map(absent.apid[i]) = 0;
        absent.reject(Report::Channel, ppid[i], 0);
        invalid.cnfg[invalid.apid[i]] = UINT32_MAX;
        invalid.reject(Report::Channel, ppid[i], 0);
        duplicate.map(44) = duplicate.map(duplicate.apid[i]);
        duplicate.cnfg[44] = 1;
        duplicate.reject(Report::Channel, ppid[i], 0);
        duplicate.cnfg[44] = duplicate.cnfg[duplicate.apid[i]] = 0;
        duplicate.reject(Report::Channel, ppid[i], 0);
        duplicate.cnfg[duplicate.apid[i]] = 2;
        duplicate.apid[i] = 44;
        assert(duplicate.run().ready());
    }
    f.regs[4][8] = 0; // No sampled readiness survives between invocations.
    f.reject(Report::NotReady, ppid[4], 51);
}

void integrity() {
    for (unsigned n = 0; n < 120; ++n) {
        const unsigned i = order[n / 12], p = ppid[i];
        for (int code = 1; code <= 2; ++code) {
            Fixture f;
            f.fault = n; f.error = code;
            f.reject(code == 1 ? Report::TimedOut : Report::ReadError, p, n + 1);
        }
        for (unsigned mode = 1; mode <= 4; ++mode) {
            Fixture f;
            f.fault = n; f.remap = mode;
            f.reject(Report::Unstable, mode == 4 ? ppid[(i + 1) % 5] : p, n + 1);
        }
        Fixture f;
        f.fault = n; f.flip = 1;
        const unsigned off = offsets[n % 12];
        if (off == 4 || off == 5) {
            f.reject(n < 60 && n % 12 < 2 ? Report::Type : Report::Unstable,
                     p, n + 1 + unsigned(off == 4));
        } else if (off == 8) {
            f.reject(Report::Unstable, p, n < 60 && n % 12 == 2 ? n + 7 : n + 1);
            f.flip = 8;
            if (i == 0) {
                const auto r = f.run();
                assert(r.ready() && r.rail[0].status != 0x87878787);
            } else f.reject(Report::Unstable, p, n < 60 && n % 12 == 2 ? n + 7 : n + 1);
        } else if (off == 0x46) f.reject(Report::NotReady, p, n + 1);
        else f.reject(Report::Unstable, p, 120 - i * 12);
    }
    Fixture changed;
    changed.fault = 119; changed.remap = 5;
    changed.reject(Report::Unstable, ppid[0], 120);
    Fixture subtype;
    subtype.fault = 59; subtype.flip = 0xb3 ^ 0x90;
    subtype.reject(Report::Unstable, ppid[4], 60);
}

void limits() {
    for (unsigned i = 0; i < 5; ++i) {
        const unsigned p = ppid[i];
        constexpr uint8_t flags[] = {0, 0x7f, 0xa0, 0xc0, 0xff};
        for (auto bad : flags) {
            Fixture f;
            f.regs[i][8] = bad;
            f.reject(Report::NotReady, p, 12 * i + 3);
            f.regs[i][8] = 0x80;
            f.regs[i][0x46] = bad;
            f.reject(Report::NotReady, p, 12 * i + 4);
        }
        Fixture mismatch;
        mismatch.set(i, mv[i], mv[i] + 8);
        mismatch.reject(Report::Mismatch, p, 120);
        constexpr unsigned levels[] = {0, 872, 880, 884, 888, 896, 904, 912, 920, 1200, 1792,
                                       1800, 1808, 1856, 1900, 2000, 2008, 3096, 3104, 3112, 65535};
        for (unsigned v : levels) {
            Fixture f;
            f.set(i, v, v);
            const bool ok = i == 0 ? v >= 1800 && v <= 2000 && !(v % 8) :
                            i == 2 ? v >= 880 && v <= 912 && !(v % 8) : v == mv[i];
            if (ok) assert(f.run().ready());
            else f.reject(Report::Range, p, 120);
        }
    }
    for (unsigned sub = 0; sub <= 255; ++sub) {
        Fixture f;
        f.regs[4][5] = uint8_t(sub);
        if ((sub >= 99 && sub <= 102) || (sub >= 122 && sub <= 125) ||
            (sub >= 144 && sub <= 147) || sub == 179) assert(f.run().ready());
        else f.reject(Report::Type, ppid[4], 50);
    }
}
} // namespace

int main() { routing(); integrity(); limits(); }
