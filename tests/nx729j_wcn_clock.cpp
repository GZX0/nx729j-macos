// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxWcnClock.h"
#include <assert.h>
#include <string.h>
using namespace nx_wcn;

struct Owner {
    uint8_t reg[256]{}, order[6]{};
    unsigned calls = 0, writes = 0, failed = 0, lost = 0, drop = 0;
    bool busy = false;
    Owner() {
        reg[4] = 0x10; reg[5] = 0x12; reg[0x46] = 0x80; reg[0x42] = 4;
        reg[0x45] = 1; // synthetic owner-approved drive setting
    }
    bool ownsQuiescent(unsigned page, int apid) {
        return !busy && page == 0x0ba && apid == 7 && (!lost || calls < lost);
    }
    bool acceptDrive(uint16_t kind, uint8_t drive) { return kind == 0x1012 && drive == 1; }
    bool read(unsigned page, int apid, unsigned off, uint8_t &out) {
        assert(ownsQuiescent(page, apid));
        if (++calls == failed) return false;
        out = reg[off];
        return true;
    }
    bool write(unsigned page, int apid, unsigned off, uint8_t value) {
        assert(ownsQuiescent(page, apid));
        assert(writes < 6 && (off == 0x40 || off == 0x42 || off == 0x44));
        order[writes++] = uint8_t(off);
        if (writes != drop) reg[off] = value;
        return ++calls != failed;
    }
};
int main() {
    uint32_t core[0x3000/4] = {0x70000001, 768}, cnfg[768]{};
    const br_arbiter bus{core, cnfg, 0};
    core[BR_APID_MAP/4 + 7] = 0xba00;
    Owner good;
    SleepClock clock(good);
    const Owner before = good;
    assert(clock.route(bus) && clock.state() == RouteState::Routed);
    assert(good.reg[0x40] == 1 && good.reg[0x42] == 5 && good.reg[0x44] == 2);
    Owner inherited = good;
    inherited.writes = 0;
    SleepClock original(inherited);
    assert(original.route(bus) && original.state() == RouteState::Inherited);
    assert(original.restore() && !inherited.writes);
    assert(!clock.route(bus) && clock.restore());
    const uint8_t expected[] = {0x44, 0x42, 0x40, 0x40, 0x42, 0x44};
    assert(!memcmp(expected, good.order, sizeof expected));
    assert(!memcmp(good.reg, before.reg, sizeof good.reg));
    for (unsigned i = 1; i <= good.calls; ++i) {
        Owner t;
        t.failed = i;
        SleepClock attempt(t);
        if (attempt.route(bus)) assert(!attempt.restore());
        assert(attempt.state() == RouteState::Retained && t.calls == i);
        assert(!attempt.route(bus) && !attempt.restore() && t.calls == i);
    }
    for (unsigned i = 1; i <= 6; ++i) {
        Owner t;
        t.drop = i;
        SleepClock attempt(t);
        if (attempt.route(bus)) assert(!attempt.restore());
        assert(attempt.state() == RouteState::Retained && t.writes == i);
    }
    for (unsigned reg = 0x40; reg <= 0x46; ++reg) {
        Owner t;
        t.reg[reg] ^= 0x80;
        SleepClock attempt(t);
        assert(!attempt.route(bus) && !t.writes);
    }
    Owner changed;
    SleepClock attempt(changed);
    assert(attempt.route(bus));
    changed.reg[0x42] = 4;
    assert(!attempt.restore() && changed.writes == 3 && attempt.state() == RouteState::Retained);
    for (unsigned mode = 0; mode < 5; ++mode) {
        Owner t;
        if (mode == 0) t.busy = true;
        if (mode == 1) t.reg[4] = 3;
        if (mode == 2) t.lost = 25;
        if (mode == 3) core[BR_APID_MAP/4 + 8] = 0xba00;
        if (mode == 4) { core[BR_APID_MAP/4 + 8] = 0; cnfg[7] = 1; }
        SleepClock reject(t);
        assert(!reject.route(bus) && !t.writes);
    }
}
