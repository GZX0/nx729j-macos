// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbStream.h"
#include "UsbMemory.inc"

struct Io : Owner {
    static constexpr uint32_t cb = 0x6000;
    uint32_t reg[0x8000 / 4]{};
    unsigned writes = 0, checked = 0, ticks = 0, fault = 0, failAt = 0;
    bool cleaned = false;
    Io() {
        at(0) = 0x400;
        at(0x20) = 0x48000008;
        at(0x24) = 0x10000004; // four global pages, four CBs
        at(0x28) = grant.idr2;
        at(0x800) = 0x80000060; // UFS translation is untouchable
        at(0xc00) = 1;
    }
    uint32_t &at(unsigned offset) {
        assert(!(offset % 4) && offset < sizeof reg);
        return reg[offset / 4];
    }
    bool locked(uint64_t g, Reservation) {
        return g == grant.generation && !(fault == 1 && checked == 9);
    }
    bool cleanToPoC(void *p, unsigned bytes) {
        assert(p == tables && bytes == kTableBytes && !writes);
        cleaned = true;
        if (fault == 2) tables[1024] ^= 4096;
        return true;
    }
    bool load32(uint32_t offset, uint32_t &v) {
        v = at(offset);
        if (fault == 3 && offset == cb + 0x7f4 && writes) v = 1;
        if (fault == 4 && offset == cb + 0x8f0 && checked) v = 1;
        if (fault == 5 && offset == cb + 0x24 && writes) v ^= 1;
        return true;
    }
    bool store32(uint32_t offset, uint32_t v) {
        assert(cleaned);
        assert(offset == 0x1808 || offset == 0x1008 || offset == 0x804 || offset == 0xc04 ||
               (offset >= cb && offset <= cb + 0x3c) || offset == cb + 0x610 || offset == cb + 0x7f0);
        if (offset == 0x804 || offset == 0xc04) assert(checked == 32);
        if (offset == 0x804) assert(v == 0x80000040 && at(0xc04) == 2);
        if (offset == cb + 0x610) assert(v == 9);
        at(offset) = v;
        return ++writes != failAt;
    }
    bool store64(uint32_t offset, uint64_t va) {
        assert(cleaned && offset == cb + 0x800 && va == kIova + checked * kPage &&
               !at(0x804) && at(cb) == 0xc01027 && checked < kLeaves);
        ++checked;
        return ++writes != failAt;
    }
    bool load64(uint32_t offset, uint64_t &v) {
        assert(offset == cb + 0x50 && checked);
        v = dataPa + kPage * (checked - 1);
        if (checked == 17 && fault == 6) v |= 1;
        if (checked == 32 && fault == 7) v += kPage;
        if (checked == 32 && fault == 8) at(0x804) = 0x80000070;
        return true;
    }
    void delayUs(unsigned us) { assert(us == 1 && ++ticks <= 1000); }
};

static unsigned exercise(unsigned fault, unsigned failAt, bool allowWire = false) {
    Io io;
    io.failAt = failAt;
    io.fault = fault;
    Config plan;
    assert(build(io, window, console, plan) == Status::Ok);
    Reservation slot{1, 2};
    switch (fault) {
        case 9: io.at(0) = 0; break;
        case 10: io.at(0x20) |= 1u << 26; break;
        case 11: io.at(0x24) |= 1u << 31; break;
        case 12: io.at(0x28) = 0; break;
        case 13: io.at(0x808) = 0x80000040; break;
        case 14: io.at(0x808) = 0x803f0041; break; // masked alias
        case 15: io.at(0x808) = 0x80000024; io.at(0xc08) = 2; break;
        case 16: io.at(Io::cb) = 1; break;
        case 17: io.at(Io::cb + 0x58) = 2; break;
        case 18: slot.slot = 8; break;
        case 19: slot.bank = 3; break;
        case 20: slot.bank = 0; break;
        case 21: io.at(0x24) |= 3u << 16; break;
        case 22: io.at(0x1808) = 1; break;
        case 23: io.at(0x1008) = 1; break;
        case 24: io.at(0x804) = 4; break;
        case 25: io.at(0xc04) = 1; break;
        case 26: io.at(Io::cb + 0x8f0) = 1; break;
        case 27: io.at(0x20) |= 1u << 8; break;
        case 28: io.at(0x20) = 0; break;
        case 29: plan.sid = 0x60; break;
    }
    Stream stream(io);
    bool ok = stream.attach(slot, window, plan, allowWire);
    assert(ok == (!fault && !failAt));
    const unsigned writes = io.writes;
    if (ok) assert(stream.state() == StreamState::Mapped && io.at(0x804) == 0x80000040);
    else if (fault >= 9 || fault == 2) assert(!writes && stream.state() == StreamState::Rejected);
    else {
        assert(writes && stream.state() == StreamState::Retained);
        if (fault) assert(io.at(0x804) != 0x80000040);
    }
    if (failAt) assert(writes == failAt);
    assert(!stream.attach(slot, window, plan) && io.writes == writes);
    assert(io.at(0x800) == 0x80000060 && io.at(0xc00) == 1);
    return writes;
}

// The measured NX729J Apps SMMU has no ATOS registers. Expose only
// global configuration, streams and one context. Make any attempted
// translation operation (even a status read) a test failure.
struct WireIo : Owner {
    static constexpr unsigned cb = 130 * 4096;
    uint32_t global[0x2000 / 4]{}, context[4096 / 4]{};
    unsigned loads = 0, writes = 0, ticks = 0, failRead = 0, failWrite = 0;
    unsigned corruptAt = 0, corruptReg = 0, corruptIndex = 2048;
    bool cleaned = false, timeout = false, lease = true;
    WireIo() {
        grant.idr2 = 0x5111;
        at(0) = 0x2c0406;
        at(0x20) = 0x4c017e69;
        at(0x24) = 0x60000046;
        at(0x28) = grant.idr2;
        at(0x800) = 0x80000060;
        at(0xc00) = 68;
        at(0xc04) = 2u << 16; // clean FAULT route
    }
    uint32_t &at(unsigned off) {
        assert(!(off & 3));
        if (off < sizeof global) return global[off / 4];
        assert(off >= cb && off < cb + sizeof context);
        const unsigned local = off - cb;
        assert(local != 0x50 && local != 0x54 && local < 0x800);
        return context[local / 4];
    }
    bool locked(uint64_t g, Reservation r) {
        return lease && g == grant.generation && r.slot == 1 && r.bank == 2;
    }
    bool cleanToPoC(void *p, unsigned bytes) {
        assert(!cleaned && !writes && p == tables && bytes == 0x4000);
        cleaned = true;
        return true;
    }
    bool load32(uint32_t off, uint32_t &v) {
        v = at(off);
        if (off == cb + 0x7f4 && writes == 12 && (timeout || ticks < 2)) v = 1;
        return ++loads != failRead;
    }
    bool store32(uint32_t off, uint32_t v) {
        const unsigned order[]{0x1808, 0x1008, cb + 0x10, cb + 0x30, cb + 0x20,
                               cb + 0x24, cb + 0x28, cb + 0x2c, cb + 0x38, cb + 0x3c,
                               cb + 0x618, cb + 0x7f0, cb, 0xc04, 0x804};
        assert(cleaned && writes < 15 && off == order[writes]);
        if (off == cb + 0x618 || off == cb + 0x7f0) assert(v == 0);
        if (off == cb) assert(ticks == 2 && v == 0xc01027);
        if (off == 0xc04) assert(!at(0x804) && v == 2);
        if (off == 0x804) assert(at(0xc04) == 2 && v == 0x80000040);
        at(off) = v;
        if (++writes == corruptAt) {
            if (corruptIndex < 2048) tables[corruptIndex] ^= 1;
            else if (corruptReg == 0x808) at(corruptReg) = 0x803f0041; // masked alias
            else if (corruptReg == UINT32_MAX) lease = false;
            else at(corruptReg) ^= 2;
        }
        return writes != failWrite;
    }
    bool store64(uint32_t, uint64_t) { assert(false); return false; }
    bool load64(uint32_t, uint64_t &) { assert(false); return false; }
    void delayUs(unsigned us) { assert(us == 1 && ++ticks <= 1000); }
};

static void wireAttach(WireIo &io, bool success, bool optIn = true) {
    Config plan{};
    assert(build(io, window, console, plan) == Status::Ok);
    Stream stream(io);
    const bool ok = optIn ? stream.attach({1, 2}, window, plan, true) :
                            stream.attach({1, 2}, window, plan);
    assert(ok == success);
    assert(stream.state() == (ok ? StreamState::Mapped :
           io.writes ? StreamState::Retained : StreamState::Rejected));
    assert(io.at(0x800) == 0x80000060 && io.at(0xc00) == 68);
    if (io.writes < 15) assert(!io.at(0x804));
    if (io.writes < 14) assert(io.at(0xc04) == (io.corruptReg == 0xc04 ? 0x20002 : 0x20000));
    if (ok) assert(io.writes == 15 && io.at(0x804) == 0x80000040 && io.at(0xc04) == 2);
    if (io.failRead) assert(io.loads == io.failRead);
    if (io.failWrite) assert(io.writes == io.failWrite);
    const unsigned writes = io.writes, loads = io.loads;
    assert(!stream.attach({1, 2}, window, plan, true));
    assert(io.writes == writes && io.loads == loads);
}

static void wire() {
    WireIo baseline;
    wireAttach(baseline, true);
    WireIo off;
    wireAttach(off, false, false);
    assert(!off.writes && !off.cleaned);
    // Every bit of the four-register signature matters. Clearing
    // ATOSNS selects real ATOS and is tested with the original model.
    const unsigned signature[]{0, 0x20, 0x24, 0x28};
    for (unsigned offReg : signature) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            if (offReg == 0x20 && bit == 26) continue;
            WireIo io;
            io.at(offReg) ^= 1u << bit;
            wireAttach(io, false);
            assert(!io.writes && !io.cleaned);
        }
    }
    WireIo stale;
    stale.grant.idr2 = 0x1011; // same OAS, different owner geometry
    wireAttach(stale, false);
    assert(!stale.writes);
    for (unsigned n = 1; n <= baseline.loads; ++n) {
        WireIo io;
        io.failRead = n;
        wireAttach(io, false);
    }
    for (unsigned n = 1; n <= 15; ++n) {
        WireIo io;
        io.failWrite = n;
        wireAttach(io, false);
    }
    WireIo stuck;
    stuck.timeout = true;
    wireAttach(stuck, false);
    assert(stuck.writes == 12 && stuck.ticks == 1000);
    // Late changes after enable, route and publication, even if the
    // initial individual register readbacks were successful.
    constexpr unsigned b = WireIo::cb;
    const unsigned changed[]{0, 0x20, 0x24, 0x28, 0x1008, 0x1808, b, b + 0x10, b + 0x20,
                             b + 0x24, b + 0x28, b + 0x2c, b + 0x30, b + 0x38, b + 0x3c,
                             b + 0x58, b + 0x7f4, 0x808, 0xc04, UINT32_MAX};
    for (unsigned stage = 13; stage <= 15; ++stage) {
        for (unsigned offReg : changed) {
            WireIo io;
            io.corruptAt = stage;
            io.corruptReg = offReg;
            wireAttach(io, false);
            assert(io.writes == stage);
        }
        const unsigned entries[]{2, 639, 640, 1024, 1055, 1056, 2047};
        for (unsigned index : entries) {
            WireIo io;
            io.corruptAt = stage;
            io.corruptIndex = index;
            wireAttach(io, false);
            assert(io.writes == stage);
        }
    }
}

static void walk() {
    WireIo io;
    Config c{};
    assert(build(io, window, console, c) == Status::Ok);
    auto valid = [&]() { return detail::walkWireTables(io, window, c, c.ttbr0); };
    assert(valid());
    for (unsigned i = 0; i < 2048; ++i) {
        tables[i] ^= 1;
        assert(!valid());
        tables[i] ^= 1;
    }
    const unsigned active[]{2, 640, 1024, 1055};
    for (unsigned i : active) {
        for (unsigned bit = 0; bit < 64; ++bit) {
            tables[i] ^= UINT64_C(1) << bit;
            assert(!valid());
            tables[i] ^= UINT64_C(1) << bit;
        }
    }
    for (unsigned bit = 0; bit < 64; ++bit)
        assert(!detail::walkWireTables(io, window, c, c.ttbr0 ^ (UINT64_C(1) << bit)));
    for (unsigned page = 1; page <= 36; ++page) {
        for (unsigned defect = 2; defect <= 6; ++defect) {
            Owner bad{};
            bad.bad = page;
            bad.defect = defect;
            assert(!detail::walkWireTables(bad, window, c, c.ttbr0));
        }
    }
    assert(valid());
}

int main() {
    const unsigned writes = exercise(0, 0);
    assert(writes == 47);
    for (unsigned n = 1; n <= writes; ++n) exercise(0, n);
    for (unsigned n = 1; n <= 29; ++n) exercise(n, 0);
    assert(exercise(0, 0, true) == 47);
    exercise(6, 0, true); // an ATOS fault must never grant a software fallback
    exercise(7, 0, true);
    exercise(10, 0, true); // unknown ATOSNS geometry
    wire();
    walk();
}
