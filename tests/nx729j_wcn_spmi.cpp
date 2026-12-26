// SPDX-License-Identifier: BSD-2-Clause-Patent
// In-memory arbiter and PMIC replies only. No SPMI write channel exists here.
#include "NxWcnSpmi.h"
#include <assert.h>
#include <string.h>

using namespace nx_wcn;
static_assert(pages == 9 && gpio3 == 8, "SPMI report layout");
constexpr uint16_t ppids[] = {0x6a7, 0x1cf, 0x69e, 0x4a4, 0x6a4, 0x6aa, 0x4c1, 0x4c3, 0xba};
constexpr int ids[] = {0, 44, 6, 508, 4, 103, 16, 66, 767};
constexpr unsigned railRegs[] = {4, 5, 8, 0x46, 0x40, 0x41};
constexpr unsigned pinRegs[] = {4, 5, 0x46, 0x40, 0x41, 0x42, 0x44};

struct Arb {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    br_arbiter bus{core, cnfg, 0};
    uint8_t regs[9][0x47]{};
    struct Reply { int id; unsigned error; Reading sample; } replies[9]{};
    Observation out{};
    unsigned calls[9]{}, logs = 0;
    unsigned injectPage = 9, injectRead = 0;
    int rc = 0;
    uint8_t flip = 0;

    void map(unsigned apid, unsigned ppid, unsigned ee) {
        // Unrelated bits in both registers must not affect matching.
        core[0x2000 / 4 + apid] = 0x81000043u | (ppid << 8);
        cnfg[apid] = 0xfffffff8u | ee;
    }
    Arb() {
        core[0] = 0x70000001;
        core[1] = 0xfffff800u | 768;
        for (unsigned i = 0; i < 9; ++i) {
            map(ids[i], ppids[i], i % 8);
            auto *r = regs[i];
            r[4] = i == 1 || i == 6 || i == 7 ? 4 : 0x1c;
            r[5] = 0x0b;
            r[8] = (i & 1) ? 0x80 : 0x7f;
            r[0x46] = (i & 2) ? 0xff : 1;
            r[0x40] = uint8_t(0x80 + i);
            r[0x41] = uint8_t(0x11 + i);
        }
        map(768, ppids[0], 0);  // outside the advertised APID range
        auto *pin = regs[8];
        pin[4] = 0x10; pin[5] = 0x13;
        pin[0x40] = 1; pin[0x41] = 0; pin[0x46] = 0x80;
        pin[0x42] = 5; pin[0x44] = 2;
    }
    int run() {
        memset(&out, 0xff, sizeof out);  // stale data must not survive
        auto read = [&](int id, unsigned reg, uint8_t *dst) {
            assert(logs < 9 && id >= 0 && id < 768 && dst);
            assert(((core[0x2000 / 4 + id] >> 8) & 0xfff) == ppids[logs]);
            const unsigned n = calls[logs]++;
            const unsigned width = logs == 8 ? 7 : 6;
            assert(n < width * 2 && reg < sizeof regs[0]);
            assert(reg == (logs == 8 ? pinRegs : railRegs)[n % width]);
            *dst = regs[logs][reg];
            if (injectPage != logs || injectRead != n) return 0;
            *dst ^= flip;
            return rc;
        };
        auto log = [&](unsigned page, int id, unsigned err, const Reading &r) {
            assert(logs < 9 && page == ppids[logs]);
            if (err) assert(!r.raw() && !r.pull && !r.source);
            replies[logs++] = {id, err, r};
        };
        const int status = observe(bus, read, log, out);
        uint32_t selected = 0;
        for (unsigned i = 0; i < 9; ++i) {
            assert(out.kinds[i] == replies[i].sample.kind);
            assert(((out.errors >> (3 * i)) & 7) == replies[i].error);
            if (i < logs && replies[i].id >= 0 && !(cnfg[replies[i].id] & 7)) selected |= 1u << i;
        }
        assert(out.owned == selected && !(out.errors >> 27));
        return status;
    }
    void rejected() {
        assert(run() == -2 && !logs && !out.valid && !out.failed && !out.clock && !out.clockMux);
        assert(!out.regulated && !out.enabled && !out.errors && !out.owned);
        for (auto v : out.kinds) assert(v == 0);
        for (auto v : out.selector) assert(v == 0);
        for (auto n : calls) assert(n == 0);
    }
    void failed(unsigned i, unsigned err, unsigned reads) {
        const bool timeout = err == Timeout;
        assert(run() == (timeout ? -3 : -4));
        assert(logs == (timeout ? i + 1 : 9));
        assert(replies[i].error == err && calls[i] == reads);
        assert(out.failed == (1u << i) && out.errors == (err << (3 * i)));
        const unsigned valid = timeout ? (1u << i) - 1 : 0x1ffu ^ (1u << i);
        assert(out.valid == valid && out.enabled == (valid & 0xcc) && out.regulated == (valid & 0xaa));
        for (unsigned n = 0; n < 8; ++n) {
            if (!(valid & (1u << n))) assert(!out.selector[n]);
        }
        if (!(valid & 0x100)) assert(!out.clock && !out.clockMux);
        for (unsigned n = i + 1; n < 9; ++n) assert(calls[n] == (timeout ? 0u : n == 8 ? 14u : 12u));
    }
};

static void limits() {
    constexpr uint32_t versions[] = {0, 0x60000001, 0x70000000, 0x70000002, 0x80000001};
    for (auto v : versions) { Arb a; a.core[0] = v; a.rejected(); }
    constexpr unsigned counts[] = {0, 1, 767, 769, 1024, 2047};
    for (auto n : counts) { Arb a; a.core[1] = n; a.rejected(); }
    Arb first; first.bus.core = nullptr; first.rejected();
    Arb second; second.bus.cnfg = nullptr; second.rejected();
    Arb foreign; foreign.bus.ee = 1; foreign.rejected();
}

static void routing() {
    Arb missing;
    missing.map(0, 0x7a7, 0);  // same peripheral byte, wrong SID
    missing.failed(0, Missing, 0);
    assert(missing.replies[0].id == -1);
    Arb foreign;
    foreign.map(32, ppids[1], 2);
    foreign.failed(1, Ambiguous, 0);
    assert(foreign.replies[1].id == -2);
    Arb duplicate;
    duplicate.map(31, ppids[8], 0);
    duplicate.failed(8, Ambiguous, 0);
    assert(duplicate.out.owned == 1 && !duplicate.out.kinds[8]);
    Arb unique;
    unique.map(32, ppids[1], 7);
    unique.map(72, ppids[1], 0);
    unique.map(150, ppids[1], 3);
    unique.map(151, ppids[0], 5);
    assert(unique.run() == 2 && unique.replies[1].id == 72 && unique.replies[0].id == 0);
    assert(unique.out.owned == 0x103);
    Arb previous;
    // Old LDO guesses must not be used as fallbacks.
    previous.map(ids[1], 0x14e, 0);
    previous.map(ids[6], 0x440, 0);
    previous.map(ids[7], 0x442, 0);
    assert(previous.run() == -4 && previous.out.failed == 0xc2);
    assert(!previous.calls[1] && !previous.calls[6] && !previous.calls[7]);
}

static void valid() {
    Arb a;
    const Arb pristine;
    assert(a.run() == 2 && a.logs == 9 && !a.out.failed && a.out.valid == 0x1ff);
    assert(!a.out.errors && a.out.owned == 0x101);
    assert(!memcmp(a.core, pristine.core, sizeof a.core) && !memcmp(a.cnfg, pristine.cnfg, sizeof a.cnfg));
    assert(a.out.enabled == 0xcc && a.out.regulated == 0xaa);
    for (unsigned i = 0; i < 9; ++i) {
        const auto &log = a.replies[i];
        assert(log.id == ids[i] && !log.error && a.calls[i] == (i == 8 ? 14 : 12));
        if (i == 8) continue;
        assert(log.sample.kind == (i == 1 || i == 6 || i == 7 ? 0x040b : 0x1c0b));
        assert(a.out.selector[i] == 0x1180 + 0x101 * i);
        assert(!log.sample.pull && !log.sample.source);
    }
    assert(a.replies[8].sample.kind == 0x1013 && a.out.clock == 0x00800001 && a.out.clockMux == 0x0205);
    Arb raw;
    raw.regs[8][0x40] = 0x82; raw.regs[8][0x41] = 0x67; raw.regs[8][0x46] = 0xa3;
    raw.regs[8][0x42] = 0xef; raw.regs[8][0x44] = 0x98;
    assert(raw.run() == 2 && raw.out.clock == 0x00a36782 && raw.out.clockMux == 0x98ef);
    assert(raw.out.enabled == 0xcc && raw.out.regulated == 0xaa);
}

static void types() {
    constexpr unsigned types[] = {0, 3, 4, 5, 0x10, 0x1c, 0x21, 0x22, 0xff};
    for (unsigned i = 0; i < 9; ++i) {
        for (auto t : types) {
            Arb a;
            a.regs[i][4] = uint8_t(t);
            const bool accepts = i == 8 ? t == 0x10 : i == 1 || i == 6 || i == 7
                ? t == 4 || t == 0x21 : t == 3 || t == 0x1c || t == 0x22;
            if (accepts) assert(a.run() == 2);
            else a.failed(i, WrongType, 2);
            assert(a.replies[i].sample.kind == (t << 8 | a.regs[i][5]));
        }
    }
    for (unsigned sub = 0; sub < 256; ++sub) {
        Arb a;
        a.regs[8][5] = uint8_t(sub);
        if (sub >= 0x10 && sub <= 0x13) assert(a.run() == 2);
        else a.failed(8, WrongType, 2);
    }
}

static void faults() {
    for (unsigned i = 0; i < 9; ++i) {
        const unsigned width = i == 8 ? 7 : 6;
        for (unsigned n = 0; n < width * 2; ++n) {
            for (int rc = 1; rc <= 2; ++rc) {
                Arb a;
                a.injectPage = i; a.injectRead = n; a.rc = rc;
                a.failed(i, rc == 1 ? Timeout : Denied, n + 1);
            }
            if (n < width) continue;
            Arb a;
            a.injectPage = i; a.injectRead = n;
            a.flip = 1;
            if (n == width && i != 8) a.flip = a.regs[i][4] == 4 ? 4 ^ 0x21 : 0x1c ^ 3;
            if (n == width && i == 8) a.failed(i, WrongType, width + 2);
            else a.failed(i, Changed, width * 2);
        }
    }
    Arb mixed;
    mixed.map(0, 0x7a7, 0);
    mixed.regs[2][4] = 0xff;
    mixed.injectPage = 4; mixed.rc = 1;
    assert(mixed.run() == -3 && mixed.out.valid == 0xa && mixed.out.failed == 0x15 && mixed.logs == 5);
    assert(mixed.out.errors == (Missing | WrongType << 6 | Timeout << 12));
    assert(!mixed.out.owned && mixed.out.kinds[2] == 0xff0b && !mixed.out.kinds[8]);

    // Recreate the observed failed-page mask with distinct synthetic causes.
    Arb partial;
    partial.map(ids[1], 0x7cf, 0);
    partial.map(32, ppids[4], 2);
    partial.map(ids[6], ppids[6], 0);
    partial.injectPage = 6; partial.injectRead = 2; partial.rc = 2;
    partial.regs[7][4] = 0x10;
    assert(partial.run() == -4 && partial.out.valid == 0x12d && partial.out.failed == 0xd2);
    assert(partial.out.errors == (Missing << 3 | Ambiguous << 12 | Denied << 18 | WrongType << 21));
    assert(partial.out.owned == 0x141 && !partial.out.kinds[1] && !partial.out.kinds[4]);
    assert(partial.out.kinds[6] == 0x040b && partial.out.kinds[7] == 0x100b);
}

static void observerChannel() {
    // Last APID, with canaries around every observer register. The only
    // writable word is the observer command, never a PMIC data register.
    Arb a;
    uint32_t obs[768 * 8 + 1]{};
    uint32_t *ch = obs + 767 * 8;
    ch[2] = 1;
    ch[6] = 0x99887766;
    uint8_t v = 0;
    assert(!br_read8(obs, &a.bus, 767, 0x46, &v) && v == 0x66);
    assert(ch[0] == 0x08000460);
    for (unsigned i = 0; i < sizeof obs / sizeof *obs; ++i)
        if (i != 767 * 8 && i != 767 * 8 + 2 && i != 767 * 8 + 6) assert(!obs[i]);
    for (unsigned bit = 2; bit <= 8; bit <<= 1) {
        ch[2] = 1 | bit;
        assert(br_read8(obs, &a.bus, 767, 0x04, &v) == 2 && v == 0x66);
    }
    ch[2] = 0;
    assert(br_read8(obs, &a.bus, 767, 0x05, &v) == 1 && v == 0x66);
}

// Run the actual WifiProbe.cpp entry point too. The only writable map is
// the observer aperture. Give each APID a fixed synthetic one-byte reply.
namespace worker {
using IOOptionBits = unsigned;
constexpr unsigned kIOMapInhibitCache = 1, kIOMapReadOnly = 2;
struct Window { volatile uint32_t *va; };
static Arb board;
static uint32_t obs[0x6000 / 4];
static unsigned maps, releases, logs, failAt;
static bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits opts) {
    ++maps;
    assert(!w.va && maps <= 3);
    assert(opts == (maps == 3 ? 1 : 3));
    if (maps == 1) assert(base == 0xc400000 && size == sizeof board.core);
    if (maps == 2) assert(base == 0xc42d000 && size == sizeof board.cnfg);
    if (maps == 3) assert(base == 0xc440000 && size == sizeof obs);
    if (maps == failAt) return false;
    w.va = maps == 1 ? board.core : maps == 2 ? board.cnfg : obs;
    return true;
}
static void release(Window &w) {
    if (w.va) ++releases;
    w.va = nullptr;
}
static void IOLog(const char *, ...) { ++logs; }
#include "SpmiWorker.inc"

static void exercise() {
    static_assert(sizeof nx_wcn_spmi / sizeof *nx_wcn_spmi == 26, "SPMI publication layout");
    for (failAt = 0; failAt <= 3; ++failAt) {
        maps = releases = logs = 0;
        for (auto &v : nx_wcn_spmi) v = 0;
        for (unsigned i = 0; i < 9; ++i) {
            obs[8 * ids[i] + 2] = 1;
            obs[8 * ids[i] + 6] = board.regs[i][4];
        }
        nxObserveSpmi();
        nxObserveSpmi();  // a published result is final, including failures
        if (failAt) {
            assert(maps == failAt && releases == failAt - 1 && !logs && nx_wcn_spmi[0] == -1);
            for (unsigned i = 1; i < 26; ++i) assert(!nx_wcn_spmi[i]);
        } else {
            assert(maps == 3 && releases == 3 && logs == 9);
            assert(nx_wcn_spmi[0] == 2 && nx_wcn_spmi[1] == 0x1ff);
            assert(!nx_wcn_spmi[2] && !nx_wcn_spmi[3] && !nx_wcn_spmi[4]);
            for (unsigned i = 0; i < 8; ++i) assert(nx_wcn_spmi[5 + i] == 0x101 * board.regs[i][4]);
            assert(nx_wcn_spmi[13] == 0x101010 && nx_wcn_spmi[14] == 0x1010);
            assert(!nx_wcn_spmi[15] && nx_wcn_spmi[16] == 0x101);
            for (unsigned i = 0; i < 9; ++i) assert(nx_wcn_spmi[17 + i] == 0x101 * board.regs[i][4]);
        }
    }
    maps = releases = logs = failAt = 0;
    for (auto &v : nx_wcn_spmi) v = 0;
    obs[8 * ids[0] + 6] = 0x10;  // wrong type, EE0 APID
    obs[8 * ids[4] + 2] = 0;     // timeout, no later page may be touched
    nxObserveSpmi();
    assert(logs == 5 && releases == 3 && nx_wcn_spmi[0] == -3);
    assert(nx_wcn_spmi[15] == (WrongType | Timeout << 12) && nx_wcn_spmi[16] == 1);
    assert(nx_wcn_spmi[17] == 0x1010 && nx_wcn_spmi[18] == 0x0404);
    for (unsigned i = 21; i < 26; ++i) assert(!nx_wcn_spmi[i]);
}
} // namespace worker

int main() {
    limits();
    routing();
    valid();
    types();
    faults();
    observerChannel();
    worker::exercise();
    return 0;
}
