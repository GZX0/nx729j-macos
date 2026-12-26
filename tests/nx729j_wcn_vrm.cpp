// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic A17 cmd-db and DRV2 only. No RSC or PMIC mapping.
#include "NxWcnVrm.h"
#include <assert.h>
#include <string.h>

using namespace nx_wcn;
static uint8_t db[0x20000];
static uint8_t *entry(unsigned i) { return db + 144 + 24 * i; }
static uint8_t *aux(unsigned i) { return db + 144 + 0x500 + 8 * i; }
static void put16(uint8_t *p, unsigned v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
static void put32(uint8_t *p, unsigned v) { put16(p, v); put16(p + 2, v >> 16); }
static void fixture() {
    memset(db, 0, sizeof db);
    put32(db, 1);
    put32(db + 4, QCOM_CMD_DB_MAGIC);
    const char *names[] = {"smpg5", "ldob15", "smpg2", "smpe4", "smpg4", "smpg6",
                           "ldoe1", "ldoe3", "ldog1", "ldog3", "ldod1", "ldob17",
                           "cx.lvl", "mx.lvl", "SN7"};
    for (unsigned i = 0; i < 15; ++i) {
        const unsigned kind = i < 12 ? 4 : i < 14 ? 3 : 5;
        uint8_t *slave = db + (i < 12 ? 8 : i < 14 ? 24 : 40);
        put16(slave, kind);
        put16(slave + 2, 24 * (i < 12 ? 0 : i < 14 ? 12 : 14));
        put16(slave + 4, 0x500);
        put16(slave + 6, i < 12 ? 12 : i < 14 ? 2 : 1);
        memcpy(entry(i), names[i], strlen(names[i]));
        put32(entry(i) + 16, i == 0 ? 0x40560 : i == 2 ? 0x40230 : kind * 0x10000 + 16 * i);
        put16(entry(i) + 20, i < 12 ? 4 : 8);
        put16(entry(i) + 22, 8 * i);
        if (i < 12) put32(aux(i), 1);  // full VRM, not enable-only XOB
        else if (i < 14) put16(aux(i) + 2, 0x100);
        else { put32(aux(i), 1000); put16(aux(i) + 4, 16); }
    }
}

enum class Fault { None, Timeout, Lost, LostAfterRead, MissingIrq, OtherIrq, NotIdle, NoEnable,
                   Incomplete, BadMessage, BadAddress, Stale, Stuck, OtherBusy,
                   BeforeWriteBit, BeforeAddress, BeforeWait, AllOnes, Reserved, ChangedIrq,
                   DroppedControl, LateWait, ForeignAfterRead, StuckEnable };
struct Bus {
    uint32_t regs[0x2000 / 4]{};
    uint32_t reply[30]{};
    unsigned perPass;
    bool refuse = false, leased = false, lost = false;
    unsigned claims = 0, releases = 0, writes = 0, waits = 0, responses = 0;
    unsigned failWrite = 0, failedRequest = 0;
    Fault fault = Fault::None;

    explicit Bus(bool extended = false) : perPass(extended ? 15 : 6) {
        constexpr uint32_t first[] = {852, 0, 6, 980, 1, 7, 1900, 1, 6, 1350, 1, 7, 880, 1, 3};
        for (unsigned i = 0; i < perPass; ++i) reply[i] = reply[i + perPass] = first[i];
        reg(0) = 0x30000;
        reg(0xd00) = 1;
        reg(0xd28) = reg(0xfc8) = reg(0x1268) = 1;
        reg(0xd3c) = 0xfeedface;  // don't write CMD_DATA on reads
        reg(0xd40) = 1u << 16;    // old result before first trigger
        reg(0xd44) = 0xffffffff;
    }
    uint32_t &reg(uint32_t offset) {
        assert(!(offset & 3) && offset < sizeof regs);
        return regs[offset / 4];
    }
    bool claim() {
        ++claims;
        assert(!leased);
        if (refuse) return false;
        leased = true;
        return true;
    }
    bool owns() const { return leased && !lost; }
    void release() {
        assert(owns() && writes % 9 == 0);
        leased = false;
        ++releases;
    }
    uint32_t load(uint32_t offset) {
        assert(owns());
        if (offset == 0xd44) {
            // Linux reads RESP_DATA before clearing TRIGGER and ENABLE.
            assert(writes % 9 == 5 && responses + 1 == waits);
            assert(reg(0xd04) == 1 && reg(0xd28) == 1 && (reg(0xd40) & 0x10000));
            if (fault == Fault::LostAfterRead && responses == failedRequest) lost = true;
            if (fault == Fault::ForeignAfterRead && responses == failedRequest) reg(0xd04) |= 4;
            ++responses;
        }
        return reg(offset);
    }
    bool store(uint32_t offset, uint32_t value) {
        // v3 read is length 8 with RESP_REQ, without WRITE. This whitelist
        // also forbids changes to IRQ_ENABLE, CMD_DATA and every other TCS.
        constexpr unsigned offsets[] = {0xd34, 0xd38, 0xd2c, 0xd24, 0xd24, 0xd24, 0xd24, 0xd2c, 0xd08};
        constexpr unsigned addresses[] = {0x40560, 0x40564, 0x40568, 0x40230, 0x40234, 0x40238,
            0x40050, 0x40054, 0x40058, 0x40040, 0x40044, 0x40048, 0x40060, 0x40064, 0x40068};
        const unsigned slot = writes % 9, request = writes / 9;
        const unsigned values[] = {0x108, addresses[request % perPass], 1, 0x10000, 0x1010000, 0x10000, 0, 0, 1};
        assert(owns() && request < perPass * 2 && offsets[slot] == offset && values[slot] == value);
        assert(slot < 5 ? responses == request : responses == request + 1);
        if (++writes == failWrite) return false;
        if (offset == 0xd08) {
            assert(!reg(0xd24) && !reg(0xd2c) && reg(0xd04) == 1);
            if (fault != Fault::Stuck || request != failedRequest) reg(0xd04) = 0;
            if (fault == Fault::OtherBusy && request == failedRequest) reg(0x126c) = 1;
        } else {
            reg(offset) = value;
            if (slot == 3 && request == failedRequest) {
                if (fault == Fault::Stale) reg(0xd04) = 1;
                if (fault == Fault::BeforeWriteBit) reg(0xd34) |= 1u << 16;
                if (fault == Fault::BeforeAddress) reg(0xd38) ^= 4;
                if (fault == Fault::BeforeWait) reg(0xd20) = 1;
            }
            if (slot == 7 && fault == Fault::StuckEnable && request == failedRequest) reg(0xd2c) = 1;
            if (slot == 4) {
                assert(!reg(0xd04));
                reg(0xd28) = reg(0xd40) = 0;
            }
        }
        return true;
    }
    bool waitDone(unsigned ms) {
        assert(owns() && ms == 100 && writes == waits * 9 + 5);
        const unsigned request = waits++;
        reg(0xd28) = 1;
        reg(0xd04) = 1;
        reg(0xd40) = (1u << 16) | ((request & 1) << 8);
        reg(0xd44) = reply[request];
        if (request != failedRequest) return true;
        switch (fault) {
            case Fault::Timeout: return false;  // even a late IRQ cannot qualify this transaction
            case Fault::Lost: lost = true; break;
            case Fault::MissingIrq: reg(0xd04) = 0; break;
            case Fault::OtherIrq: reg(0xd04) = 3; break;
            case Fault::NotIdle: reg(0xd28) = 0; break;
            case Fault::NoEnable: reg(0xd2c) = 0; break;
            case Fault::Incomplete: reg(0xd40) = 1u << 8; break;
            case Fault::BadMessage: reg(0xd34) ^= 1u << 16; break;
            case Fault::BadAddress: reg(0xd38) ^= 4; break;
            case Fault::AllOnes: reg(0xd40) = 0xffffffff; break;
            case Fault::Reserved: reg(0xd40) |= 1; break;
            case Fault::ChangedIrq: reg(0xd00) ^= 2; break;
            case Fault::DroppedControl: reg(0xd24) = 0; break;
            case Fault::LateWait: reg(0xfc0) = 1; break;
            default: break;
        }
        return true;
    }
};

template<class Sample>
static void empty(const Sample &out) {
    for (const auto &v : out.rail) assert(!v.mv && !v.enabled && !v.mode);
}
static void refused(Bus &io, const uint8_t *data = db, size_t size = sizeof db) {
    VrmReader<Bus> reader(io);
    VrmSample out{};
    out.rail[1].mv = 900;
    assert(!reader.sample(data, size, out));
    empty(out);
    if (!io.claims) {
        VrmExtendedSample more{};
        more.rail[4].mode = 1;
        assert(!reader.sampleExtended(data, size, more));
        empty(more);
    }
    assert(!reader.held() && !io.leased && !io.writes && !io.waits);
}
static void routes() {
    Bus io;
    refused(io, nullptr);
    refused(io, db, sizeof db - 1);
    db[4] = 0;
    refused(io);
    for (unsigned i = 0; i <= 2; i += 2) {
        fixture();
        entry(i)[0] = 'x';
        refused(io);
        fixture();
        put32(entry(i) + 16, 0x140820);
        refused(io);
        fixture();
        put32(entry(i) + 16, 0x40074);  // physical alias of L3E
        refused(io);
        for (unsigned length = 0; length < 4; ++length) {
            fixture();
            put16(entry(i) + 20, length);
            refused(io);
        }
        for (unsigned type = 0; type < 16; ++type) {
            if (type == 1) continue;
            fixture();
            put32(aux(i), 0x1010u | type);  // XOB (2) and unknown types
            refused(io);
        }
        fixture();
        put16(db + 12, 0xffff);
        put16(entry(i) + 22, 0xffff);
        refused(io);
    }
    fixture();
    put16(db + 56, 4);
    put16(db + 58, 24 * 15);
    put16(db + 60, 0x500);
    put16(db + 62, 1);
    memcpy(entry(15), "alias", 5);
    put32(entry(15) + 16, 0x140568);
    put16(entry(15) + 20, 4);  // a valid AUX type must not mask an alias
    refused(io);
    assert(!io.claims);
    fixture();
}
static void preflight() {
    Bus taken;
    taken.refuse = true;
    refused(taken);
    assert(taken.claims == 1 && !taken.releases);
    constexpr struct { unsigned off, value; } bad[] = {
        {0, 0x20000}, {0, 0x40500}, {0xd00, 6}, {0xd00, 0xffffffff}, {0xd00, 9},
        {0xd04, 1}, {0xd04, 4}, {0xd20, 1}, {0xfc0, 2}, {0x1260, 4},
        {0xd24, 0x10000}, {0xd28, 0}, {0xd2c, 0x40},
        {0xfc4, 0x10000}, {0xfc8, 0}, {0xfcc, 4},
        {0x1264, 0x10000}, {0x1268, 0}, {0x126c, 1},
    };
    for (auto r : bad) {
        Bus io;
        io.reg(r.off) = r.value;
        refused(io);
        assert(io.claims == 1 && io.releases == 1);
    }
}
static void success() {
    // The rail type is only the low nibble, not the entire AUX word.
    put32(aux(0), 0x12345671);
    put16(entry(2) + 20, 8);
    Bus io;
    VrmReader<Bus> reader(io);
    VrmSample out{};
    assert(reader.sample(db, sizeof db, out));
    assert(io.writes == 108 && io.waits == 12 && io.responses == 12);
    assert(!reader.held() && !io.leased && io.claims == 1 && io.releases == 1);
    assert(io.reg(0xd00) == 1 && !io.reg(0xd04) && !io.reg(0xd24) && !io.reg(0xd2c));
    assert(io.reg(0xd3c) == 0xfeedface);
    assert(out.rail[0].mv == 852 && !out.rail[0].enabled && out.rail[0].mode == 6);
    assert(out.rail[1].mv == 980 && out.rail[1].enabled == 1 && out.rail[1].mode == 7);

    Bus full(true);
    full.reg(0xd00) = 7;
    VrmReader<Bus> extended(full);
    VrmExtendedSample more{};
    assert(extended.sampleExtended(db, sizeof db, more));
    assert(full.writes == 270 && full.waits == 30 && full.responses == 30);
    assert(!extended.held() && !full.leased && full.claims == 1 && full.releases == 1);
    assert(full.reg(0xd00) == 7 && !full.reg(0xd04) && !full.reg(0xd24) && !full.reg(0xd2c));
    assert(full.reg(0xd3c) == 0xfeedface);
    for (unsigned i = 0; i < 5; ++i) {
        assert(more.rail[i].mv == full.reply[3 * i] && more.rail[i].enabled == full.reply[3 * i + 1]);
        assert(more.rail[i].mode == full.reply[3 * i + 2]);
    }
}
static void sharedRoutes() {
    auto reject = []() {
        Bus io(true);
        VrmReader<Bus> reader(io);
        VrmExtendedSample out{};
        out.rail[4].mv = 880;
        assert(!reader.sampleExtended(db, sizeof db, out));
        empty(out);
        assert(!io.claims && !io.writes && !reader.held());
    };
    for (unsigned n = 4; n <= 6; ++n) {
        fixture();
        put32(aux(n), 2); // XOB shared rail: don't touch it on either path
        reject();
        Bus io;
        VrmReader<Bus> old(io);
        VrmSample original{};
        assert(old.sample(db, sizeof db, original) && io.waits == 12);
        for (unsigned type = 0; type < 16; ++type) {
            if (type == 1) continue;
            fixture();
            put32(aux(n), 0x23450u | type);
            reject();
        }
        fixture();
        put16(entry(n) + 20, 3);
        reject();
        fixture();
        put32(entry(n) + 16, 0x140890); // unsupported address bits
        reject();
        fixture();
        put32(entry(n) + 16, 0x40560); // same address as smpg5
        reject();
        fixture();
        put16(db + 12, 0xffff);
        put16(entry(n) + 22, 0xffff);
        reject();
        fixture();
        memcpy(entry(11), entry(n), 8); // duplicate name
        reject();
        for (unsigned field = 0; field < 16; field += 4) {
            fixture();
            put16(db + 56, 4);
            put16(db + 58, 24 * 15);
            put16(db + 60, 0x500);
            put16(db + 62, 1);
            memcpy(entry(15), "unknown", 7);
            put32(entry(15) + 16, 0x140000 + 16 * n + field);
            put16(entry(15) + 20, 4);
            reject();
        }
    }
    fixture();
}

static bool run(Bus &io, VrmReader<Bus> &reader) {
    if (io.perPass == 6) {
        VrmSample out{};
        out.rail[1].enabled = 1;
        if (reader.sample(db, sizeof db, out)) return true;
        empty(out);
    } else {
        VrmExtendedSample out{};
        out.rail[4].enabled = 1;
        if (reader.sampleExtended(db, sizeof db, out)) return true;
        empty(out);
    }
    return false;
}
static void quarantined(Bus &io, unsigned count) {
    VrmReader<Bus> reader(io);
    assert(!run(io, reader));
    assert(reader.held() && io.leased && !io.releases && io.writes == count);
    const unsigned waits = io.waits;
    VrmSample out{};
    VrmExtendedSample extended{};
    assert(!reader.sample(db, sizeof db, out) && !reader.sampleExtended(db, sizeof db, extended));
    assert(io.writes == count && io.waits == waits && io.claims == 1 && !io.releases);
}
static void faults(bool extended) {
    const unsigned count = extended ? 30 : 12;
    for (unsigned i = 1; i <= count * 9; ++i) {
        Bus io(extended);
        io.failWrite = i;
        quarantined(io, i);
    }
    constexpr Fault failures[] = {Fault::Timeout, Fault::Lost, Fault::LostAfterRead, Fault::MissingIrq, Fault::OtherIrq,
        Fault::NotIdle, Fault::NoEnable, Fault::Incomplete, Fault::BadMessage, Fault::BadAddress,
        Fault::Stale, Fault::Stuck, Fault::OtherBusy, Fault::BeforeWriteBit, Fault::BeforeAddress,
        Fault::BeforeWait, Fault::AllOnes, Fault::Reserved, Fault::ChangedIrq, Fault::DroppedControl,
        Fault::LateWait, Fault::ForeignAfterRead, Fault::StuckEnable};
    for (auto f : failures) {
        for (unsigned i = 0; i < count; ++i) {
            Bus io(extended);
            io.failedRequest = i;
            io.fault = f;
            const bool preTrigger = f == Fault::Stale || f == Fault::BeforeWriteBit ||
                                    f == Fault::BeforeAddress || f == Fault::BeforeWait;
            const unsigned writes = preTrigger ? 4 : f == Fault::Stuck || f == Fault::OtherBusy ? 9 :
                                    f == Fault::StuckEnable ? 8 : 5;
            quarantined(io, i * 9 + writes);
        }
    }
    // Completed, released requests can still return malformed or unstable
    // data. Nothing from either pass is published on those failures.
    for (unsigned i = 0; i < count; ++i) {
        constexpr uint32_t reserved[] = {0x2000, 2, 8};
        for (unsigned which = 0; which < 3; ++which) {
            Bus io(extended);
            if (which == 0) io.reply[i] |= reserved[i % 3];
            if (which == 1) io.reply[i] = 0xffffffff;
            if (which == 2) io.reply[i] ^= 1;
            VrmReader<Bus> reader(io);
            assert(!run(io, reader));
            const unsigned last = which == 2 && i < io.perPass ? i + io.perPass : i;
            assert(io.waits == last + 1 && io.responses == io.waits);
            assert(!reader.held() && !io.leased && io.releases == 1);
        }
    }
}

int main() {
    fixture();
    success();
    preflight();
    faults(false);
    faults(true);
    routes();
    sharedRoutes();
    return 0;
}
