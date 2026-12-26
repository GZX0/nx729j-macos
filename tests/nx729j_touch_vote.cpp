// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic DRV2. Only the caller can issue the existing RPMh transaction.
#include "NxTouchVote.h"
#include <assert.h>
#include <string.h>

constexpr uint32_t rail = 0x40560, slot = 0x1240, waitReg = 0x1260;
constexpr unsigned dbSize = 0x20000;
static uint8_t db[dbSize];
static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
}
static void database() {
    memset(db, 0, sizeof db);
    put32(db + 4, QCOM_CMD_DB_MAGIC);
    db[8] = 4;
    db[14] = 1;
    memcpy(db + 144, "ldob14", 6);
    put32(db + 160, rail);
}

struct Bus {
    uint32_t regs[0x2000 / 4]{};
    uint64_t token = 15;
    unsigned writes = 0, reads = 0, loseAt = 0, changeWaitAt = 0;
    bool stuck = false, reject = false;
    Bus() {
        reg(0) = 0x30001;
        reg(0xd00) = 1;
        reg(0xd28) = reg(0xfc8) = reg(0x1268) = 1;
    }
    uint32_t &reg(uint32_t off) {
        assert(!(off & 3) && off < sizeof regs);
        return regs[off / 4];
    }
    uint64_t lease() const { return token; }
    uint32_t load(uint32_t off) {
        ++reads;
        if (reads == loseAt) ++token;
        if (reads == changeWaitAt) reg(waitReg) = 0xf;
        return reg(off);
    }
    bool store(uint32_t off, uint32_t value) {
        assert(!writes && token == 15 && off == waitReg && !value && reg(waitReg) == 7);
        assert(!reg(0x1264) && !reg(0x126c) && !reg(0xd04));
        ++writes;
        if (reject) return false;
        if (!stuck) reg(off) = value;
        return true;
    }
    void callerWrite(QcomRpmhWrite w) {
        if (w.offset == 8) reg(0xd04) &= ~w.value;
        else reg(0xd00 + w.offset) = w.value;
    }
};

struct Trial {
    Bus io;
    nxtouch::TouchVote<Bus> vote{io};
    QcomRscLayout layout = qcom_rsc_layout(0x30001);
    QcomRpmhWrite writes[24]{};
    unsigned n = 0;
    void bind() { assert(vote.bind(db, sizeof db)); }
    void prepare() {
        bind();
        assert(vote.begin());
        const uint32_t addr[] = {rail + 8, rail, rail + 4}, data[] = {7, 3200, 1};
        n = qcom_rpmh_active_request(&layout, 2, addr, data, 3, writes, 24);
        assert(n == 15);
        for (unsigned i = 0; i + 1 < n; ++i) io.callerWrite(writes[i]);
    }
    void trigger(bool irq = true) {
        assert(vote.armed());
        io.callerWrite(writes[n - 1]);
        io.reg(0xd04) = irq ? 4 : 0;
        for (unsigned i = 0; i < 3; ++i)
            io.reg(slot + 0x40 + i * 24) = i == 1 ? 0x10100 : 0x10000;
    }
    void finish() {
        assert(vote.completed());
        n = qcom_rpmh_finish(&layout, 2, writes, 24);
        assert(n == 3);
        for (unsigned i = 0; i < n; ++i) io.callerWrite(writes[i]);
        assert(!io.writes && io.reg(waitReg) == 7);
    }
    void refused() {
        assert(!vote.restore() && !vote.restore() && !io.writes);
    }
};

static void badDatabase() {
    for (unsigned i = 0; i < 10; ++i) {
        database();
        Trial t;
        switch (i) {
            case 0: db[4] ^= 1; break;
            case 1: db[8] = 3; break;
            case 2: db[144] ^= 1; break;
            case 3: put32(db + 160, rail + 4); break;
            case 4: put32(db + 160, 0x30560); break;
            case 5: db[14] = db[15] = 255; break;
            case 6: db[14] = 2; memcpy(db + 168, "ldob14", 6); put32(db + 184, rail + 16); break;
            case 7: db[14] = 2; memcpy(db + 168, "other", 5); put32(db + 184, rail + 12); break;
            case 8: db[14] = 2; memcpy(db + 168, db + 144, 24); break;
        }
        assert(!t.vote.bind(db, i == 9 ? dbSize - 1 : dbSize));
        assert(!t.vote.begin() && !t.io.reads);
        t.refused();
    }
    database();
}

// Interrupt every observation, including a lease released and reacquired
// under the same pointer. Returning to a valid value must not permit retry.
static void corrupt(unsigned stage, uint32_t off, uint32_t bits) {
    Trial t;
    if (!stage) t.bind(); else t.prepare();
    if (stage >= 2) t.trigger();
    if (stage >= 3) t.finish();
    if (off) t.io.reg(off) ^= bits;
    else t.io.token = bits;
    if (!stage) assert(!t.vote.begin());
    if (stage == 1) assert(!t.vote.armed());
    if (stage == 2) assert(!t.vote.completed());
    if (stage == 3) assert(!t.vote.restore());
    if (off) t.io.reg(off) ^= bits;
    else t.io.token = 15;
    t.refused();
}
int main() {
    badDatabase();
    unsigned restoreReads = 0;
    for (unsigned i = 0; i < 3; ++i) {
        Trial t;
        t.io.reg(0xd00) = i;
        if (i == 2) t.io.reg(slot + 0x40) = 0x10000; // fresh IRQ required
        t.prepare();
        t.trigger(i != 0);
        t.finish();
        Bus expected = t.io;
        expected.reg(waitReg) = 0;
        assert(t.vote.restore() && t.io.writes == 1 && !t.vote.restore());
        assert(!memcmp(t.io.regs, expected.regs, sizeof expected.regs));
        restoreReads = t.io.reads - expected.reads;
    }
    for (unsigned stage = 0; stage <= 3; ++stage) {
        corrupt(stage, 0, 0);
        if (stage) corrupt(stage, 0, 16);
        corrupt(stage, 0xd00, 4);
        corrupt(stage, 0xd04, 1);
        for (unsigned i = 0; i < 3; ++i) {
            for (unsigned off = 0x20; off <= 0x2c; off += 4)
                corrupt(stage, 0xd00 + 0x2a0 * i + off, 1);
            if (!stage) continue;
            for (unsigned off = 0x34; off <= 0x40; off += 4)
                corrupt(stage, slot + 24 * i + off, 1);
            corrupt(stage, slot + 24 * i + 0x38, 16);
            if (stage == 2) corrupt(stage, slot + 24 * i + 0x40, 1u << 16);
            if (stage == 3) corrupt(stage, slot + 24 * i + 0x40, 1u << 8);
        }
        if (stage) corrupt(stage, 0xd00, 1);
    }
    corrupt(2, 0x1264, 1u << 24);
    corrupt(3, 0xd04, 4);
    corrupt(0, waitReg, 7);
    {
        Trial t;
        t.io.reg(0) = 0x20000;
        t.bind();
        assert(!t.vote.begin());
        t.refused();
    }
    {
        Trial t;
        t.prepare();
        t.io.reg(slot + 0x40) = 0x10000;
        t.trigger(false);
        assert(!t.vote.completed());
        t.refused();
    }
    {
        Trial t;
        t.prepare();
        t.trigger();
        assert(t.vote.completed());
        t.refused(); // caller did not run finish
    }
    {
        Trial t;
        t.prepare();
        t.trigger();
        t.refused(); // no successful completion observation
    }
    for (unsigned i = 0; i < 2; ++i) {
        Trial t;
        t.prepare();
        t.trigger();
        t.finish();
        t.io.stuck = !i;
        t.io.reject = i;
        assert(!t.vote.restore() && !t.vote.restore() && t.io.writes == 1);
    }
    // Enumerate loss or a foreign WAIT change at every read before store.
    for (unsigned i = 1; i <= restoreReads; ++i) {
        Trial t;
        t.prepare();
        t.trigger();
        t.finish();
        t.io.loseAt = t.io.reads + i;
        assert(!t.vote.restore());
        if (t.io.writes) break; // readback after a completed store
        Trial u;
        u.prepare();
        u.trigger();
        u.finish();
        u.io.changeWaitAt = u.io.reads + i;
        u.refused();
    }
}
