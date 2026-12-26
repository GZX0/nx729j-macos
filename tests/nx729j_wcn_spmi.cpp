// SPDX-License-Identifier: BSD-2-Clause-Patent
// In-memory arbiter and PMIC replies only. No SPMI write channel exists here.
#include "NxWcnSpmi.h"
#include "NxUsbSense.h"
#include "NxUsbObserver.h"
#include "NxWcnS4g.h"
uint32_t nx_usb::ObserverGuard::state = 0;
#include <assert.h>
#include <string.h>

using namespace nx_wcn;
static_assert(pages == 9 && gpio3 == 8, "SPMI report layout");
constexpr uint16_t ppids[] = {0x6a7, 0x1cf, 0x69e, 0x4a4, 0x6a4, 0x6aa, 0x4c1, 0x4c3, 0xba};
constexpr int ids[] = {0, 44, 6, 508, 4, 103, 16, 66, 767};
constexpr unsigned railRegs[] = {4, 5, 8, 0x46, 0x40, 0x41};
constexpr unsigned pinRegs[] = {4, 5, 0x46, 0x40, 0x41, 0x42, 0x44};
constexpr unsigned pinDetail[] = {4, 5, 0x46, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45};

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
    uint8_t s4gFlip[36]{};
    bool detailed = false;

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
            const unsigned width = logs == 8 ? (detailed ? 9 : 7) : 6;
            assert(n < (detailed && logs == 4 ? 36 : width * 2) && reg < sizeof regs[0]);
            assert(reg == (logs == 8 ? (detailed ? pinDetail : pinRegs) : railRegs)[n % width]);
            *dst = regs[logs][reg];
            if (logs == 4) *dst ^= s4gFlip[n];
            if (injectPage != logs || injectRead != n) return 0;
            *dst ^= flip;
            return rc;
        };
        auto log = [&](unsigned page, int id, unsigned err, const Reading &r) {
            assert(logs < 9 && page == ppids[logs]);
            if (err) assert(!r.raw() && !r.pull && !r.source && !r.dtest && !r.drive);
            replies[logs++] = {id, err, r};
        };
        const int status = detailed ? observe(bus, read, log, out, true) : observe(bus, read, log, out);
        if (!detailed || !(out.valid & 0x100)) assert(!out.gpioAux);
        else assert(out.gpioAux == (0x10000u | uint32_t(regs[8][0x43]) << 8 | regs[8][0x45]));
        if (!detailed || calls[4] <= 12) {
            assert(!out.s4gFirst && !out.s4gSecond && !out.s4gChecks && !out.s4gError && !out.s4gLast);
        } else {
            assert(out.s4gFirst != out.s4gSecond && out.s4gChecks == (calls[4] - 1) / 12);
            assert(out.failed & 0x10);
            assert(!((out.valid | out.enabled | out.regulated) & 0x10) && !out.selector[4]);
        }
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
        for (unsigned n = i + 1; n < 9; ++n)
            assert(calls[n] == (timeout ? 0u : n == 8 ? (detailed ? 18u : 14u) : 12u));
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

static void s4gDetail() {
    // Replay the Wire S4G and GPIO3 bytes. Only the published masks and
    // selectors are known for the other rails, so model their status bits.
    Arb link;
    link.detailed = true;
    constexpr uint16_t kind[] = {0x1c11, 0x4ae, 0x1c11, 0x1c11, 0x1c11, 0x1c11, 0x4ad, 0x4ad, 0x1012};
    constexpr uint16_t sel[] = {0x354, 0x708, 0x354, 0x3c4, 0x518, 0x740, 0x380, 0x4b0};
    link.map(ids[0], ppids[0], 1);
    for (unsigned i = 0; i < 9; ++i) {
        auto *r = link.regs[i];
        r[4] = uint8_t(kind[i] >> 8); r[5] = uint8_t(kind[i]);
        if (i == 8) break;
        r[8] = r[0x46] = (0xfa & (1 << i)) ? 0x80 : 0;
        r[0x40] = uint8_t(sel[i]); r[0x41] = uint8_t(sel[i] >> 8);
    }
    link.regs[8][0x40] = link.regs[8][0x44] = 0;
    link.regs[8][0x42] = 4;
    link.regs[8][0x45] = 1;
    link.regs[4][8] = 0x87;
    link.s4gFlip[8] = 0x08;
    assert(link.run() == -4 && link.out.valid == 0x1ef && link.out.failed == 0x10);
    assert(link.out.enabled == 0xea && link.out.regulated == 0xea && link.out.owned == 0x100);
    assert(link.out.clock == 0x800000 && link.out.clockMux == 4 && link.out.errors == 0x6000);
    for (unsigned i = 0; i < 8; ++i) assert(link.out.selector[i] == (i == 4 ? 0 : sel[i]));
    assert(!memcmp(link.out.kinds, kind, sizeof kind));
    assert(link.out.gpioAux == 0x10001 && link.calls[8] == 18);
    assert(link.out.s4gFirst == 0x87800518 && link.out.s4gSecond == 0x8f800518);
    assert(link.calls[4] == 24 && link.out.s4gChecks == 1 && !link.out.s4gError);
    assert(link.out.s4gLast == 0x87800518 && !link.out.selector[4]);

    Arb stable;
    stable.detailed = true;
    assert(stable.run() == 2 && stable.calls[4] == 12);
    for (unsigned n = 6; n < 12; ++n) {
        Arb a;
        a.detailed = true;
        a.s4gFlip[n] = n == 6 ? 0x1c ^ 3 : 1;
        a.failed(4, Changed, n < 8 ? 8 : 24);
        if (n < 8) continue;
        constexpr unsigned shift[] = {24, 16, 0, 8};
        assert(a.out.s4gFirst == 0x7f011584 && a.out.s4gSecond == (0x7f011584 ^ (1u << shift[n - 8])));
        assert(!a.out.s4gError && a.out.s4gLast == a.out.s4gFirst);
    }
    Arb other;
    other.detailed = true;
    other.injectPage = 3; other.injectRead = 8; other.flip = 1;
    other.failed(3, Changed, 12);

    // Change both pairs differently. Preserve the original mismatch even
    // if the third pair agrees on a new value or terminates on a fault.
    auto prepare = [](Arb &a) {
        a.detailed = true;
        a.s4gFlip[10] = 0xff;
        a.s4gFlip[21] = 1;
    };
    auto original = [](const Arb &a) {
        assert(a.out.s4gFirst == 0x7f011584 && a.out.s4gSecond == 0x7f01157b);
    };
    Arb settled;
    prepare(settled);
    settled.s4gFlip[29] = settled.s4gFlip[35] = 0xff;
    settled.failed(4, Changed, 36);
    original(settled);
    assert(!settled.out.s4gError && settled.out.s4gLast == 0x7f01ea84);
    Arb changing;
    prepare(changing);
    changing.s4gFlip[35] = 1;
    changing.failed(4, Changed, 36);
    original(changing);
    assert(changing.out.s4gError == Changed && !changing.out.s4gLast);

    for (unsigned n = 12; n < 36; ++n) {
        for (int rc = 1; rc <= 2; ++rc) {
            Arb a;
            prepare(a);
            a.injectPage = 4; a.injectRead = n; a.rc = rc;
            const unsigned err = rc == 1 ? Timeout : Denied;
            a.failed(4, err, n + 1);
            original(a);
            assert(a.out.s4gError == err && !a.out.s4gLast);
        }
        if (n % 6) continue;
        for (unsigned mode = 0; mode < 3; ++mode) {
            Arb a;
            prepare(a);
            if (mode == 0) a.s4gFlip[n] = 0x1c ^ 4;
            if (mode == 1) a.s4gFlip[n] = 0x1c ^ 3;
            if (mode == 2) a.s4gFlip[n + 1] = 1;
            const unsigned err = mode ? Changed : WrongType;
            a.failed(4, err, n + 2);
            original(a);
            assert(a.out.s4gError == err && !a.out.s4gLast);
        }
    }
}

static void gpioDetail() {
    Arb stable;
    stable.detailed = true;
    stable.regs[8][0x43] = 0x85;
    stable.regs[8][0x45] = 0xca;
    assert(stable.run() == 2 && stable.calls[8] == 18 && stable.out.gpioAux == 0x185ca);
    assert(stable.out.clock == 0x800001 && stable.out.clockMux == 0x205);
    Arb zeros;
    zeros.detailed = true;
    assert(zeros.run() == 2 && zeros.out.gpioAux == 0x10000);
    for (unsigned n = 0; n < 18; ++n) {
        for (int rc = 1; rc <= 2; ++rc) {
            Arb a;
            a.detailed = true;
            a.injectPage = 8; a.injectRead = n; a.rc = rc;
            a.failed(8, rc == 1 ? Timeout : Denied, n + 1);
        }
        if (n < 9) continue;
        Arb a;
        a.detailed = true;
        a.injectPage = 8; a.injectRead = n; a.flip = 1;
        a.failed(8, n == 9 ? WrongType : Changed, n <= 10 ? 11 : 18);
    }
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
// the observer aperture. Give each APID a fixed synthetic one-byte reply
// except when varying the S4G status byte to check the publication order.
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
static bool varyStatus, wireRail;
static unsigned vsetReads;
static unsigned statusReads;
static auto br_read8 = [](volatile uint32_t *base, const br_arbiter *arb, int id, uint8_t reg, uint8_t *value) {
    if (wireRail && id == ids[4]) {
        if (reg == 0x42 || reg == 0x43) ++vsetReads;
        switch (reg) {
        case 4: *value = 0x1c; break;
        case 5: *value = 0x11; break;
        case 8: *value = ++statusReads == 2 ? 0x8f : 0x87; break;
        case 0x46: *value = 0x80; break;
        case 0x40: case 0x42: *value = 0x18; break;
        case 0x41: case 0x43: *value = 5; break;
        default: assert(false);
        }
        return 0;
    }
    if (id == 91 || id == 92) {
        if (id == 91) *value = reg == 4 ? 0x51 : 0x47;
        else *value = reg == 4 ? 2 : reg == 5 ? 0xae : reg == 6 ? 4 : reg == 10 ? 32 : 43;
        return 0;
    }
    const int rc = ::br_read8(base, arb, id, reg, value);
    if (!rc && varyStatus && id == ids[4] && reg == 8) {
        ++statusReads;
        if (statusReads == 2) *value ^= 0x80;
        if (statusReads > 2) *value ^= 0x40;
    }
    return rc;
};
#include "SpmiWorker.inc"

static void exercise() {
    static_assert(sizeof nx_wcn_spmi / sizeof *nx_wcn_spmi == 32, "SPMI publication layout");
    for (failAt = 0; failAt <= 3; ++failAt) {
        maps = releases = logs = 0;
        for (auto &v : nx_wcn_spmi) v = 0;
        for (unsigned i = 0; i < 9; ++i) {
            obs[8 * ids[i] + 2] = 1;
            obs[8 * ids[i] + 6] = board.regs[i][4];
        }
        nxObserveSpmi(false);
        nxObserveSpmi(true);  // a published result is final, including failures
        if (failAt) {
            assert(maps == failAt && releases == failAt - 1 && !logs && nx_wcn_spmi[0] == -1);
            for (unsigned i = 1; i < 32; ++i) assert(!nx_wcn_spmi[i]);
        } else {
            assert(maps == 3 && releases == 3 && logs == 9);
            assert(nx_wcn_spmi[0] == 2 && nx_wcn_spmi[1] == 0x1ff);
            assert(!nx_wcn_spmi[2] && !nx_wcn_spmi[3] && !nx_wcn_spmi[4]);
            for (unsigned i = 0; i < 8; ++i) assert(nx_wcn_spmi[5 + i] == 0x101 * board.regs[i][4]);
            assert(nx_wcn_spmi[13] == 0x101010 && nx_wcn_spmi[14] == 0x1010);
            assert(!nx_wcn_spmi[15] && nx_wcn_spmi[16] == 0x101);
            for (unsigned i = 0; i < 9; ++i) assert(nx_wcn_spmi[17 + i] == 0x101 * board.regs[i][4]);
            for (unsigned i = 26; i < 32; ++i) assert(!nx_wcn_spmi[i]);
        }
    }
    assert(!nx_typec[0]);
    board.map(91, 0x701, 0);
    board.map(92, 0x72b, 1);
    varyStatus = true;
    for (unsigned detail = 0; detail < 2; ++detail) {
        maps = releases = logs = failAt = statusReads = 0;
        for (auto &v : nx_wcn_spmi) v = 0;
        nxObserveSpmi(detail != 0);
        assert(logs == 9 && releases == 3 && nx_wcn_spmi[0] == -4);
        assert(nx_wcn_spmi[1] == 0x1ef && nx_wcn_spmi[2] == 0x10 && !nx_wcn_spmi[9]);
        assert(nx_wcn_spmi[15] == 0x6000 && statusReads == (detail ? 4 : 2));
        if (detail) {
            assert(nx_wcn_spmi[26] == 0x1c1c1c1c && uint32_t(nx_wcn_spmi[27]) == 0x9c1c1c1c);
            assert(nx_wcn_spmi[28] == 1 && !nx_wcn_spmi[29] && nx_wcn_spmi[30] == 0x5c1c1c1c);
            assert(nx_wcn_spmi[31] == 0x11010);
            assert(nx_typec[0] == 2 && nx_typec[1] == 0x5147 && nx_typec[2] == 0x2ae);
            assert(nx_typec[3] == 1 && nx_typec[4] == 4 && nx_typec[5] == 32 && nx_typec[6] == 43);
            for (auto &v : nx_typec) v = 0;
        } else {
            for (unsigned i = 26; i < 32; ++i) assert(!nx_wcn_spmi[i]);
        }
    }
    varyStatus = false;
    assert(!nx_wcn_vset[0] && !vsetReads);
    wireRail = true;
    for (unsigned detail = 0; detail < 2; ++detail) {
        maps = releases = logs = failAt = statusReads = 0;
        for (auto &v : nx_wcn_spmi) v = 0;
        nxObserveSpmi(detail != 0);
        assert(nx_wcn_spmi[0] == -4 && nx_wcn_spmi[2] == 0x10 && !nx_wcn_spmi[9]);
        if (!detail) assert(!nx_wcn_vset[0] && !vsetReads);
        else {
            assert(vsetReads == 4 && nx_wcn_vset[0] == 2 && nx_wcn_vset[1] == 0x1c11);
            assert(nx_wcn_vset[2] == 1304 && nx_wcn_vset[3] == 1304);
            assert(uint32_t(nx_wcn_vset[4]) == 0x87878787 && nx_wcn_vset[5] == 128 && nx_typec[0] == 2);
            for (auto &v : nx_wcn_vset) v = 0;
            for (auto &v : nx_typec) v = 0;
        }
    }
    wireRail = false;
    maps = releases = logs = failAt = 0;
    for (auto &v : nx_wcn_spmi) v = 0;
    obs[8 * ids[0] + 6] = 0x10;  // wrong type, EE0 APID
    obs[8 * ids[4] + 2] = 0;     // timeout, no later page may be touched
    nxObserveSpmi(true);
    nx_usb::ObserverGuard retired;
    assert(!retired.ready());
    assert(logs == 5 && releases == 3 && nx_wcn_spmi[0] == -3 && !nx_typec[0]);
    assert(nx_wcn_spmi[15] == (WrongType | Timeout << 12) && nx_wcn_spmi[16] == 1);
    assert(nx_wcn_spmi[17] == 0x1010 && nx_wcn_spmi[18] == 0x0404);
    for (unsigned i = 21; i < 32; ++i) assert(!nx_wcn_spmi[i]);
}
} // namespace worker

int main() {
    limits();
    routing();
    valid();
    types();
    faults();
    s4gDetail();
    gpioDetail();
    observerChannel();
    worker::exercise();
    return 0;
}
