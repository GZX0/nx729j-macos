// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include "../package/NxAdspWatchdog.h"
#include "../package/NxPdc3.h"

using nx_adsp::Pdc6;
using nx_adsp::Watchdog;
constexpr auto rising = Pdc6::decode(0x30200, 14);
constexpr unsigned flags = 0xa007;
static_assert(Pdc6::pin == 6 && Pdc6::spi == 486 && Pdc6::intid == 518);
static_assert(Pdc6::versionOffset == 0x1000 && Pdc6::configOffset == 0x128 && Pdc6::bankOffset == 0x10);
static_assert(rising.matches(518, flags));

static void snapshots() {
    const uint32_t invalid[] = {0, UINT32_MAX};
    for (auto version : invalid) {
        auto p = Pdc6::decode(version, 14, 64);
        assert(p.trigger == -1 && p.enabled == -1);
    }
    assert(Pdc6::decode(0x30200, UINT32_MAX).enabled == -1);
    assert(Pdc6::decode(0x301ff, 14).enabled == -1);
    assert(Pdc6::decode(0x301ff, 14, UINT32_MAX).enabled == -1);
    for (unsigned type = 0; type < 8; ++type) {
        for (unsigned en = 0; en < 2; ++en) {
            // Deliberately disagree on the legacy and per-pin enables.
            const auto old = Pdc6::decode(0x301ff, type | ((1u - en) << 3), 2 | (en << 6));
            const auto current = Pdc6::decode(0x30200, 0x200 | type | (en << 3), (1u - en) << 6);
            assert(current.enabled == int(en) && current.enabled == old.enabled);
            assert(current.trigger == old.trigger);
            assert(current.trigger == (type == 1 || type == 3 || type == 5 ? -1 : int(type)));
            assert(current.matches(518, flags) == (type == 6 && en));
        }
    }
    assert(!rising.matches(486, flags)); // SPI is not the INTID
    for (unsigned n = 0; n < 7; ++n) assert(!rising.matches(518, 0xa000 | n));
    assert(!rising.matches(518, UINT32_MAX));
    assert(!rising.matches(518, 0xa00f));
}

static void rejected() {
    for (unsigned i = 0; i < 4; ++i) {
        Watchdog w;
        assert(!w.beginStart() && !w.started() && !w.ready());
        assert(!w.confirm(i == 0 ? Pdc6{} : rising, i == 1 ? -1 : 0, i == 2 ? 513 : 518, i == 3 ? 3 : flags));
        assert(w.state() == Watchdog::Rejected && !w.edge());
        assert(!w.confirm(rising, 0, 518, flags) && !w.beginStart());
        assert(!w.allowHandover() && !w.allowClients());
    }
}

static void advance(Watchdog &w, unsigned phase) {
    if (phase >= 1) assert(w.confirm(rising, 0, 518, flags));
    if (phase >= 2) assert(w.beginStart());
    if (phase >= 3) assert(w.started());
    if (phase >= 4) assert(w.ready());
    assert(w.allowHandover() == (phase >= 3) && w.allowClients() == (phase == 4));
}

namespace {
using nx_adsp::Pdc3;
struct Bank {
    unsigned ver = 0x30000, cfg = 4, bits = 0x81;
    unsigned spi=0x80000002, spiReads=0, spiFlip=0;
    enum Fault { None, Unreadable, Revoke, Resume, Unmask, Neighbor } spiFault = None;
    unsigned faultAt = 0, writesAtFault = 0, readsAtFault = 0;
    unsigned reads = 0, writes = 0, checks = 0, change = 0, lost = 0, missed = 0;
    bool phantom = false, running = false, revoked = false, parent = true;
    bool owned() {
        if (++checks == lost) revoked = true;
        return !revoked;
    }
    bool stopped() { return !running; }
    bool readSpi(unsigned off,uint32_t &v) {
        assert(!revoked && !running && parent && off==0x3c);
        if (++spiReads==spiFlip) spi^=0x40;
        if (spiReads==faultAt) {
            writesAtFault=writes;
            readsAtFault=reads;
            if (spiFault==Unreadable) return false;
            if (spiFault==Revoke) revoked=true;
            if (spiFault==Resume) running=true;
            if (spiFault==Unmask) parent=false;
            if (spiFault==Neighbor) spi^=0x80;
        }
        v=spi;
        return true;
    }
    bool maskedQuiet(unsigned id) { assert(id == 518); return parent && !(phantom && writes); }
    bool read(unsigned off, uint32_t &v) {
        assert(!revoked && !running && parent);
        if (++reads == change) bits ^= 2;
        assert(off == 0x1000 || off == 0x128 || off == 0x10);
        v = off == 0x1000 ? ver : off == 0x128 ? cfg : bits;
        return true;
    }
    bool writeSync(unsigned off, uint32_t v) {
        assert(!revoked && !running && parent && !(phantom && writes));
        if (++writes == missed) return true; // lost store
        if (off == 0x128) {
            assert(!(bits & 64) && (v ^ cfg) == 2);
            cfg = v;
        } else {
            assert(off == 0x10 && cfg == 6 && (v ^ bits) == 64);
            bits = v;
        }
        return true;
    }
};
void sharedBank() {
    Bank good{};
    Pdc3 c{};
    assert(c.arm(good) == Pdc3::Armed && good.bits == 0xc1 && good.cfg == 6);
    const unsigned armChecks = good.checks, armReads = good.reads, armSpi = good.spiReads;
    good.bits ^= 0x80000002; // another pin changes between leases
    good.spi ^= 0x80;
    assert(c.release(good) == Pdc3::Off && good.cfg == 4 && good.bits == 0x80000083);
    assert(good.writes == 4);
    assert(good.spi==0x80000082);
    // A read can complete after a lease or the parent's quiet state is
    // lost. Include the final SPI read before each write and return.
    constexpr Bank::Fault faults[]={Bank::Unreadable,Bank::Revoke,Bank::Resume,Bank::Unmask,Bank::Neighbor};
    for (auto fault: faults) {
        for (unsigned n=1;n<=good.spiReads;++n) {
            if (fault==Bank::Neighbor && (n==1 || n==armSpi+1)) continue;
            Bank b{};
            b.faultAt=n;
            b.spiFault=fault;
            c={};
            if (n<=armSpi) assert(c.arm(b)!=Pdc3::Armed);
            else assert(c.arm(b)==Pdc3::Armed && c.release(b)==Pdc3::Uncertain);
            assert(b.writes==b.writesAtFault);
            if (fault!=Bank::Neighbor) assert(b.reads==b.readsAtFault && b.spiReads==n);
        }
    }
    for (unsigned i=0;i<11;++i) {
        Bank b{};
        if (i == 0) b.ver = 0x30200;
        if (i == 1) b.cfg = 0x104;
        if (i == 2) b.bits |= 64u;
        if (i == 3) b.bits = ~64u;
        if (i == 4) b.bits = UINT32_MAX;
        if (i == 5) b.revoked = true;
        if (i == 6) b.parent = false;
        if (i == 7) b.running = true;
        if (i == 8) b.cfg = 6;
        if (i == 9) b.spi |= 64;
        if (i == 10) b.spi = UINT32_MAX;
        c={};
        assert(c.arm(b) != Pdc3::Armed && !b.writes);
    }
    for (unsigned n=1;n<=good.spiReads;++n) {
        Bank b{};
        b.spiFlip=n;
        c={};
        if (n<=armSpi) assert(c.arm(b)!=Pdc3::Armed);
        else assert(c.arm(b)==Pdc3::Armed && c.release(b)==Pdc3::Uncertain);
        assert(b.spiReads==n && (b.spi&64));
    }
    for (unsigned n=1;n<=good.checks;++n) {
        Bank b{};
        b.lost = n;
        c={};
        if (n<=armChecks) assert(c.arm(b)!=Pdc3::Armed);
        else assert(c.arm(b)==Pdc3::Armed && c.release(b)==Pdc3::Uncertain);
        assert(b.revoked);
    }
    for (unsigned n=1;n<=good.reads;++n) {
        Bank b{};
        b.change=n;
        c={};
        const auto r=c.arm(b);
        if (n<=armReads && n>3) assert(r!=Pdc3::Armed);
        else {
            assert(r==Pdc3::Armed);
            const auto stop=c.release(b);
            assert(stop == (n>armReads+3 ? Pdc3::Uncertain : Pdc3::Off));
        }
        assert(b.bits & 2);
    }
    for (unsigned n=1;n<=4;++n) {
        Bank b{};
        b.missed=n;
        c={};
        if (n<=2) assert(c.arm(b)==Pdc3::Uncertain);
        else assert(c.arm(b)==Pdc3::Armed && c.release(b)==Pdc3::Uncertain);
        assert(c.arm(b)==Pdc3::Uncertain && c.release(b)==Pdc3::Uncertain && b.writes==n);
    }
    Bank b{};
    b.phantom=true;
    c={};
    assert(c.arm(b)==Pdc3::Uncertain && b.writes==1 && !(b.bits & 64));
    b={}; c={};
    assert(c.arm(b)==Pdc3::Armed);
    b.running=true;
    assert(c.release(b)==Pdc3::Uncertain && b.writes==2);
}
}

int main() {
    sharedBank();
    snapshots();
    rejected();
    // Inject the interrupt at each boundary, including inside attach
    // and inside PAS. The first event is retained across rollback.
    for (unsigned phase = 0; phase <= 4; ++phase) {
        Watchdog w;
        advance(w, phase);
        assert(w.edge() && !w.edge());
        const auto cause = phase < 2 ? Watchdog::EarlyEdge : Watchdog::Fault;
        assert(w.state() == cause && !w.allowHandover() && !w.allowClients());
        assert(!w.confirm(rising, 0, 518, flags) && !w.beginStart() && !w.started() && !w.ready());
        w.beginCleanup();
        assert(!w.edge());
        w.retire();
        assert(w.state() == cause);

        Watchdog stopping;
        advance(stopping, phase);
        stopping.beginCleanup();
        assert(!stopping.allowHandover() && !stopping.allowClients());
        assert(!stopping.edge() && stopping.state() == Watchdog::CleanupEdge);
        stopping.retire();
        assert(!stopping.edge() && stopping.state() == Watchdog::CleanupEdge);
    }
    Watchdog closed;
    advance(closed, 4);
    closed.beginCleanup();
    closed.retire();
    assert(!closed.edge() && closed.state() == Watchdog::Retired);
    assert(!closed.confirm(rising, 0, 518, flags));
}
