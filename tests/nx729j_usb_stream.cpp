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

static unsigned exercise(unsigned fault, unsigned failAt) {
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
    bool ok = stream.attach(slot, window, plan);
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
int main() {
    const unsigned writes = exercise(0, 0);
    assert(writes == 47);
    for (unsigned n = 1; n <= writes; ++n) exercise(0, n);
    for (unsigned n = 1; n <= 29; ++n) exercise(n, 0);
}
