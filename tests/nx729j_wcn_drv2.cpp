// SPDX-License-Identifier: BSD-2-Clause-Patent
// A synthetic read-only DRV2 window. No command or interrupt backend.
#include "NxWcnDrv2.h"
#include <assert.h>
#include <string.h>

using namespace nx_wcn;
using State = Drv2State;
using Snapshot = Drv2Snapshot;
static_assert(int(State::Unobserved) == 0 && int(State::Sampling) == 1 && int(State::Idle) == 2);
static_assert(int(State::ReadError) == -1 && int(State::Timeout) == -2 && int(State::Changed) == -3);
static_assert(int(State::Unsupported) == -4 && int(State::Invalid) == -5 && int(State::Pending) == -6);
static_assert(int(State::ForeignIrq) == -7 && int(State::Busy) == -8 && int(State::Wait) == -9);
static_assert(int(State::Tcs2Enabled) == -10 && int(State::Tcs0Masked) == -11);
static_assert(sizeof(Snapshot) == 17 * sizeof(uint32_t));

constexpr uint32_t version = 0x00030201;
// Leave unrelated fields nonzero. DRV2's capacity is bits 17:12.
constexpr uint32_t config = (16u << 27) | (8u << 12) | (5u << 6) | 4u;
constexpr uint32_t tcs(unsigned slot, unsigned field) { return 0xd00 + 672 * slot + field; }
static uint32_t expected(unsigned i) {
    if (i == 0) return 0;
    if (i == 1) return 12;
    if (i == 2) return 0xd00;
    if (i == 15) return 0xd04;
    return tcs((i - 3) / 4, 0x20 + 4 * ((i - 3) % 4));
}

struct Bus {
    uint32_t regs[0x2000 / 4]{};
    unsigned calls = 0, failAt = 32;
    Drv2Read result = Drv2Read::Ok;
    uint32_t flip = 0;
    bool omit = false;
    Snapshot out{};
    uint32_t failed = 0;

    Bus() {
        reg(0) = version;
        reg(12) = config;
        reg(0xd00) = 1;
        for (unsigned i = 0; i < 3; ++i) reg(tcs(i, 0x28)) = 1;
    }
    uint32_t &reg(uint32_t off) {
        assert(!(off & 3) && off < sizeof regs);
        return regs[off / 4];
    }
    Drv2Read operator()(uint32_t off, uint32_t &v) {
        assert(calls < 32 && off == expected(calls % 16));
        assert(off != 0xd08 && off <= 0x126c);
        const bool here = calls++ == failAt;
        if (!here || !omit) v = reg(off) ^ (here ? flip : 0);
        return here ? result : Drv2Read::Ok;
    }
    void check(State state, uint32_t issues = 0) {
        memset(&out, 0xff, sizeof out);
        assert(observeDrv2(*this, out, &failed) == state);
        assert(calls == 32 && failed == UINT32_MAX && out.issues == issues);
        assert(out.version == reg(0) && out.config == reg(12));
        assert(out.irqEnable == reg(0xd00) && out.irqStatus == reg(0xd04));
        for (unsigned i = 0; i < 3; ++i) {
            const auto &s = out.tcs[i];
            assert(s.wait == reg(tcs(i, 0x20)) && s.control == reg(tcs(i, 0x24)));
            assert(s.status == reg(tcs(i, 0x28)) && s.enabled == reg(tcs(i, 0x2c)));
        }
    }
    void reject(State state, unsigned at) {
        memset(&out, 0xff, sizeof out);
        assert(observeDrv2(*this, out, &failed) == state);
        const Snapshot empty{};
        assert(!memcmp(&out, &empty, sizeof out));
        assert(calls == at + 1 && failed == expected(at % 16));
    }
};

static void integrity() {
    for (unsigned i = 0; i < 32; ++i) {
        Bus error;
        error.failAt = i;
        error.result = Drv2Read::Error;
        error.reject(State::ReadError, i);
        Bus timeout;
        timeout.failAt = i;
        timeout.result = Drv2Read::Timeout;
        timeout.reject(State::Timeout, i);
        Bus fault;
        fault.failAt = i;
        fault.flip = ~fault.reg(expected(i % 16));
        fault.reject(State::Invalid, i);
        Bus stale;
        stale.failAt = i;
        stale.omit = true;
        stale.reject(State::Invalid, i);
        if (i >= 16) {
            Bus unstable;
            unstable.failAt = i;
            unstable.flip = 1;
            unstable.reject(State::Changed, i);
        }
    }
    Bus io;
    auto read = [&](uint32_t off, uint32_t &v) { return io(off, v) == Drv2Read::Ok; };
    assert(observeDrv2(read, io.out) == State::Idle && io.calls == 32);
    io.calls = 0;
    io.failAt = 31;
    io.result = Drv2Read::Timeout;
    assert(observeDrv2(read, io.out) == State::ReadError && !io.out.version && !io.out.config);
}

static void layout() {
    for (unsigned v = 0; v < 256; ++v) {
        if (v == 3) continue;
        Bus io;
        io.reg(0) = v << 16;
        io.reject(State::Unsupported, 0);
    }
    for (unsigned n = 0; n < 64; ++n) {
        Bus io;
        io.reg(12) = (config & ~(63u << 12)) | (n << 12);
        if (n < 8 || n > 32) io.reject(State::Unsupported, 1);
        else io.check(State::Idle);
    }
    for (unsigned n = 0; n < 32; ++n) {
        Bus io;
        io.reg(12) = (config & ~(31u << 27)) | (n << 27);
        if (n < 3 || n > 16) io.reject(State::Unsupported, 1);
        else io.check(State::Idle);
    }
}
int main() {
    layout();
    integrity();
    for (unsigned mask = 0; mask < 8; ++mask) {
        Bus io;
        io.reg(0xd00) = mask;
        const uint32_t issues = (mask & 4 ? 0x400u : 0) | (mask & 1 ? 0 : 0x800u);
        io.check(mask & 4 ? State::Tcs2Enabled : mask & 1 ? State::Idle : State::Tcs0Masked, issues);
    }
    for (unsigned bit = 0; bit < 32; ++bit) {
        Bus pending;
        pending.reg(0xd04) = 1u << bit;
        pending.check(State::Pending, bit < 3 ? 0x100 : 0x300);
        if (bit < 3) continue;
        Bus foreign;
        foreign.reg(0xd00) |= 1u << bit;
        foreign.check(State::ForeignIrq, 0x200);
    }
    for (unsigned i = 0; i < 3; ++i) {
        Bus wait;
        wait.reg(tcs(i, 0x20)) = 7;
        wait.check(State::Wait, 1u << i);
        for (unsigned off = 0x24; off <= 0x2c; off += 4) {
            Bus busy;
            busy.reg(tcs(i, off)) = off == 0x24 ? 0x1010000 : off == 0x28 ? 0 : 1;
            busy.check(State::Busy, 0x10u << i);
        }
        Bus unknown;
        unknown.reg(tcs(i, 0x28)) = 0x80000001;
        unknown.check(State::Busy, 0x10u << i);
    }
    Bus overlap;
    overlap.reg(0xd00) = 0;
    overlap.reg(0xd04) = 1;
    overlap.reg(0x1260) = 7;
    overlap.check(State::Pending, 0x904);
    Bus all;
    all.reg(0xd00) = 0x84;
    all.reg(0xd04) = 4;
    for (unsigned i = 0; i < 3; ++i) {
        all.reg(tcs(i, 0x20)) = 1u << i;
        all.reg(tcs(i, 0x2c)) = 7;
    }
    all.check(State::Pending, 0xf77);
}
