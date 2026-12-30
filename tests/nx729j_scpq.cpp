// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic Kohala SPMI observer. No SPMI writer or device access.
#include "NxScpq.h"
#include "NxAcSync.h"
#include "NxUsbObserver.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t nx_usb::ObserverGuard::state = 0;

namespace {
using nx_scpq::Snapshot;
bool is(const char *actual, const char *expected) { return actual && !strcmp(actual, expected); }

void rejected(const Snapshot &s) {
    assert(s.state < 0);
    assert(!s.chgr && !s.en && !s.ibat && !s.dcdc && !s.usb);
    assert(is(s.phase(), "unknown") && is(s.path(), "unknown"));
}

constexpr unsigned pages[] = {0x701, 0x726, 0x727, 0x729};
constexpr int ids[] = {117, 767, 0, 603}; // both ends of EE0's APID map
struct Access { unsigned page; uint8_t reg, value; };
// A strict allowlist in wire order. No status until all identities pass.
// In particular 0x2910 is the real-time IRQ register, not a latch or clear.
constexpr Access pass[] = {
    {0, 4, 0x51}, {0, 5, 0x47}, {1, 4, 2}, {1, 5, 0xa9},
    {2, 4, 2}, {2, 5, 0xaa}, {3, 4, 2}, {3, 5, 0xac},
    {1, 6, 0x83}, {1, 7, 0x10}, {1, 0x0a, 0x04}, {2, 0x0b, 0xe2}, {3, 0x10, 0x01}
};
constexpr unsigned count = sizeof pass / sizeof *pass;
constexpr unsigned total = 2 * count;

struct Bus {
    uint32_t core[0x3000 / 4]{}, cfg[0x4000 / 4]{};
    br_arbiter arb{core, cfg, 0};
    unsigned calls = 0;
    uint8_t values[total]{};
    unsigned errorAt = total, changeAfter = 0, changedPage = 0;
    bool changeOwner = false;
    int error = 2;

    Bus() {
        core[0] = 0x70000001;
        core[BR_FEATURES / 4] = 768;
        for (unsigned i = 0; i < 4; ++i) map(i) = pages[i] << 8;
        for (unsigned i = 0; i < total; ++i) values[i] = pass[i % count].value;
    }
    uint32_t &map(unsigned i) { return core[BR_APID_MAP / 4 + ids[i]]; }
    Snapshot run() {
        calls = 0;
        return nx_scpq::sample(arb, [&](int apid, uint8_t reg, uint8_t *out) {
            nx_usb::ObserverGuard concurrent;
            assert(!concurrent.ready());
            assert(calls < total && out);
            const unsigned i = calls++;
            const auto &expected = pass[i % count];
            assert(apid == ids[expected.page] && reg == expected.reg);
            if (i == errorAt) return error;
            *out = values[i];
            if (calls == changeAfter) {
                if (changeOwner) cfg[BR_CNFG_OWNER / 4 + ids[changedPage]] ^= 1;
                else map(changedPage) ^= 1u << 8;
            }
            return 0;
        });
    }
};

void capture() {
    Bus bus;
    {
        nx_usb::ObserverGuard busy;
        assert(busy.ready());
        rejected(bus.run());
        assert(!bus.calls);
    }
    const auto s = bus.run();
    assert(s.state == 2 && bus.calls == total);
    assert(s.chgr == 0x83 && s.en == 0x10 && s.ibat == 4 && s.dcdc == 0xe2 && s.usb == 1);
    assert(is(s.phase(), "fullon") && is(s.path(), "usb"));
    char text[128]{};
    assert(s.format(text, sizeof text, snprintf) > 0);
    assert(is(text, "SCPQ st=2 phase=fullon path=usb chgr=83 en=10 ibat=04 dcdc=e2 usb=01"));
    assert(s.format(text, 10, snprintf) < 0 && !text[0]);
    assert(s.format(nullptr, 0, snprintf) < 0);
    for (unsigned i = 8; i < count; ++i)
        bus.values[i] = bus.values[i + count] = i == 11 ? 1 : 0;
    const auto b = bus.run();
    assert(b.state == 2 && bus.calls == total);
    assert(is(b.phase(), "inhibit") && is(b.path(), "battery"));
    bus.errorAt = 11;
    const auto e = bus.run();
    assert(e.format(text, sizeof text, snprintf) > 0);
    assert(is(text, "SCPQ st=-4 page=727 reg=0b"));
}

void topology() {
    for (unsigned i = 0; i < 6; ++i) {
        Bus bus;
        switch (i) {
            case 0: bus.arb.ee = 1; break;
            case 1: bus.arb.core = nullptr; break;
            case 2: bus.arb.cnfg = nullptr; break;
            case 3: bus.core[0] ^= 1; break;
            case 4: bus.core[BR_FEATURES / 4] = 767; break;
            case 5: bus.core[BR_FEATURES / 4] = 769; break;
        }
        rejected(bus.run());
        assert(!bus.calls);
    }
    for (unsigned p = 0; p < 4; ++p) {
        Bus missing;
        missing.map(p) = 0;
        rejected(missing.run());
        assert(missing.calls <= 8);
        Bus ambiguous;
        ambiguous.core[BR_APID_MAP / 4 + 77] = ambiguous.map(p);
        rejected(ambiguous.run());
        assert(ambiguous.calls <= 8);
        for (unsigned where = count; where <= total; where += count) {
            for (int owner = 0; owner <= 1; ++owner) {
                Bus changed;
                changed.changedPage = p;
                changed.changeAfter = where;
                changed.changeOwner = owner != 0;
                rejected(changed.run());
                assert(changed.calls >= where);
            }
        }
    }
}

void faults() {
    for (unsigned i = 0; i < total; ++i) {
        Bus failed;
        failed.errorAt = i;
        rejected(failed.run());
        assert(failed.calls == i + 1);
        Bus different;
        different.values[i] ^= 1;
        rejected(different.run());
        if (i % count < 8) assert(different.calls <= i - i % count + 8);
        // Both rounds agree on an invalid byte. Comparison alone cannot
        // distinguish a floating bus or a different charger family.
        if (i < count) {
            Bus invalid;
            const uint8_t v = i < 8 ? uint8_t(invalid.values[i] ^ 1) : uint8_t(0xff);
            invalid.values[i] = invalid.values[i + count] = v;
            rejected(invalid.run());
            if (i < 8) assert(invalid.calls <= 8);
        }
    }
}

void decode() {
    constexpr const char *phases[] = {
        "inhibit", "trickle", "precharge", "fullon", "taper", "termination", "pause", "disabled"
    };
    Snapshot s{};
    s.state = 2;
    for (unsigned chg = 0; chg < 255; ++chg) {
        s.chgr = uint8_t(chg);
        // On PK bit 3 is an overcurrent error, not a ninth charging state.
        assert(is(s.phase(), chg & 0x38 ? "fault" : chg & 0x40 ? "unknown" : phases[chg & 7]));
    }
    for (unsigned valid = 0; valid < 2; ++valid) {
        s.chgr = valid ? 0x83 : 0;
        for (unsigned d = 0; d < 255; ++d) {
            s.dcdc = uint8_t(d);
            for (unsigned u = 0; u < 255; ++u) {
                s.usb = uint8_t(u);
                const bool usb = valid && (d == 0xe2 || d == 0xe6) && (u & 15) == 1;
                const bool battery = !valid && (d == 1 || d == 5 || d == 9 || d == 13) &&
                    ((u & 31) == 0 || (u & 31) == 4);
                assert(is(s.path(), usb ? "usb" : battery ? "battery" : "unknown"));
            }
        }
    }
    // NX729J PC -> unplugged -> PC observations. Disabled doesn't imply
    // anything about the path. UV alone cannot choose a power source.
    nx_scpq::InputCache input;
    assert(input.read(0) == -1);
    s.chgr = 7; s.dcdc = 1; s.usb = 0;
    input.update(s, 10); assert(input.read(10) == 0);
    s.usb = 0x10;
    input.update(s, 11); assert(input.read(11) == -1);
    for (int i=0; i<3; ++i) {
        Bus wire;
        const uint8_t pc[] = {0x87,0,5,0xe2,0x11}, unplugged[] = {7,0x20,5,1,4};
        for (unsigned j=0;j<5;++j)
            wire.values[8+j] = wire.values[8+j+count] = (i==1 ? unplugged : pc)[j];
        auto seen = wire.run();
        assert(is(seen.phase(), "disabled") && is(seen.path(), i==1 ? "battery" : "usb"));
        const uint64_t t = (1ull << 34) + i * 5000;
        input.update(seen, t);
        assert(input.read(t-1) == -1 && input.read(t) == (i != 1));
        assert(input.read(t+3999) == (i != 1) && input.read(t+4000) == -1);
        input.update({}, t+1);
        assert(input.read(t+1) == -1);
        input.update(seen, t);
        input.clear();
        assert(input.read(t) == -1);
        input.update(seen, UINT64_MAX);
        assert(input.read(UINT64_MAX) == -1);
        seen.usb = 0xff;
        input.update(seen, t);
        assert(input.read(t) == -1);
    }
    s.state = -1;
    s.chgr = 0x83;
    s.dcdc = 0xe2;
    s.usb = 1;
    assert(is(s.phase(), "unknown") && is(s.path(), "unknown"));
}

// Two complete passes, including independent guards around every group of
// supply words. Assert the exact address and order at each observer read.
namespace usbSupply {
using S=nx_scpq::Supply;
constexpr Access trace[]={
    {0,4,0x51},{0,5,0x47},{1,4,2},{1,5,0xa9},{2,4,2},{2,5,0xaa},{3,4,2},{3,5,0xac},
    {1,6,0x87},{2,0x0b,0xe2},{3,0x10,0x11},{2,0x0d,0},{3,0x0a,1},{3,0x0b,0x84},
    {2,6,60},{2,7,50},{2,8,30},{2,9,20},
    {2,0x0d,0},{3,0x10,0x11},{2,0x0b,0xe2},{1,6,0x87}
};
constexpr unsigned length=sizeof trace/sizeof *trace, all=2*length;
static_assert(all==44);
struct Probe:Bus {
    unsigned fail=all, flip=all, invalid=all, abortAt=all+1, collision=all;
    int failWith=2;
    S get() {
        calls=0;
        return nx_scpq::supply(arb,[&](int id,uint8_t reg,uint8_t *v){
            nx_usb::ObserverGuard guard;
            assert(!guard.ready() && v && calls<all && calls<abortAt);
            const unsigned i=calls++;
            const auto &a=trace[i%length];
            assert(id==ids[a.page] && reg==a.reg);
            if (i==fail) return failWith;
            if (i==collision) core[BR_APID_MAP/4+47]=map(2);
            *v=i%length==invalid ? 255 : a.value^(i==flip);
            return 0;
        },[&](){return calls<abortAt;});
    }
};

void bad(const S &s,int expected=0) {
    rejected(s.source);
    if (expected) assert(s.source.state==expected);
    assert(!s.boost && !s.apsd && !s.result && !s.sink() && !s.limits());
    assert(is(s.otg(),"unknown") && is(s.port(),"unknown"));
    for (auto x:s.icl) assert(!x);
    char report[128];
    assert(s.format(report,sizeof report,snprintf)>0 && !strstr(report,"icl") && !strstr(report,"otg"));
}

void check() {
    Probe p;
    S s=p.get();
    assert(s.source.state==Snapshot::Ok && p.calls==all && s.sink() && s.limits());
    char out[256];
    constexpr auto expected="USBSUPPLY st=2 path=usb chgr=87 dcdc=e2 rt=11 bst=00 apsd=01 result=84 "
                            "icl=3c321e14 otg=disabled apsd_port=cdp icl_ma=3000/2500/1500/1000 applied=0";
    assert(s.format(out,sizeof out,snprintf)==int(strlen(expected)) && is(out,expected));
    assert(s.format(out,strlen(expected),snprintf)<0 && !out[0]);
    assert(s.format(nullptr,0,snprintf)<0);
    for (unsigned i=0;i<255;++i) {
        constexpr const char *modes[]={"disabled","starting","enabled","stopping","error","unknown","unknown","unknown"};
        s.boost=i;
        assert(is(s.otg(),modes[i%8]) && s.limits()==!(i%8));
        if (i%8) assert(is(s.port(),"unknown"));
        s.boost=0;
        for (auto &v:s.icl) v=i;
        assert(s.limits()==(i<=100));
        for (auto &v:s.icl) v=60;
        s.result=i;
        const char *kind=i&64?"qc3":i&32?"qc2":i&16?"float":i&8?"dcp":i&4?"cdp":i&2?"ocp":i&1?"sdp":"unknown";
        for (unsigned st=0;st<255;++st) {
            s.apsd=st;
            assert(is(s.port(),st&1?kind:"unknown"));
        }
        s.apsd=1; s.result=1; s.source.usb=i;
        const bool usable=(i&15)==1;
        assert(s.sink()==usable && s.limits()==(usable && !(i&0xc0)));
        assert(is(s.port(),usable && !(i&0x80)?"sdp":"unknown"));
        s.source.usb=0x11;
    }
    s.source.chgr=7; s.source.dcdc=1; s.source.usb=4;
    assert(!s.limits() && is(s.port(),"unknown") && is(s.source.path(),"battery"));
    assert(s.format(out,sizeof out,snprintf)>0 && strstr(out,"icl_ma=na"));
    {
        nx_usb::ObserverGuard guard;
        assert(guard.ready()); bad(p.get(),Snapshot::Busy); assert(!p.calls);
    }
    for (unsigned i=0;i<all;++i) {
        Probe denied; denied.fail=i;
        bad(denied.get(),Snapshot::Denied); assert(denied.calls==i+1);
        Probe flip; flip.flip=i; bad(flip.get());
        Probe duplicate; duplicate.collision=i; bad(duplicate.get());
        if (i<length) { Probe floating; floating.invalid=i; bad(floating.get()); }
    }
    for (unsigned i=0;i<=all;++i) {
        Probe asleep; asleep.abortAt=i; bad(asleep.get(),Snapshot::Busy); assert(asleep.calls==i);
    }
}
void timeout(unsigned n) {
    Probe p;
    assert(n<all); p.fail=n; p.failWith=1;
    bad(p.get(),Snapshot::Timeout); assert(p.calls==n+1);
    bad(p.get(),Snapshot::Busy); assert(!p.calls);
    Bus charge; rejected(charge.run()); assert(!charge.calls);
}
} // namespace usbSupply

void acSync() {
    using nx_ac::Sync;
    Sync state{};
    usbSupply::Probe p;
    auto usb=p.get();
    // Captured PM8550B plugged state. Disabled charger is not an
    // unplug event. ICL and APSD do not establish the power source.
    usb.result=4;
    for (auto &limit:usb.icl) limit=60;
    // Same USB input after swapping from the PC to an externally
    // powered dock. Both plug orientations had these exact fields.
    auto dock=usb;
    dock.apsd=0x21; dock.result=0x10;
    for (auto &limit:dock.icl) limit=30;
    char line[256];
    assert(Sync::path(dock)==1 && is(dock.source.phase(),"disabled"));
    assert(dock.format(line,sizeof line,snprintf)>0 &&
           strstr(line,"apsd=21 result=10 icl=1e1e1e1e otg=disabled apsd_port=float icl_ma=1500/1500/1500/1500"));
    auto battery=usb;
    battery.source.chgr=7; battery.source.dcdc=1; battery.source.usb=4;
    assert(Sync::path(usb)==1 && Sync::path(battery)==0);
    auto input=usb;
    int events[8]{}, n=0, readError=0, notifyError=0, reads=0;
    unsigned delay=0;
    auto step=[&](uint64_t t) {
        return state.update([&](){return t;},[&](nx_scpq::Supply &sample){
            ++reads; t+=delay; sample=input; return readError;
        },[&](int power){
            nx_usb::ObserverGuard guard;
            assert(guard.ready() && n<8);
            if (!notifyError) events[n++]=power;
            return notifyError;
        });
    };
    assert(state.cached(0)==-1);
    assert(!step(0) && !n && state.cached(0)==-1);
    assert(step(749)==-EBUSY && reads==1 && !n);
    assert(!step(750) && n==1 && events[0]==1 && state.cached(751)==1);
    assert(!step(2000) && state.cached(5999)==1 && state.cached(6000)==-1);
    assert(!step(6000) && state.cached(6000)==-1 && n==1);
    assert(!step(7000) && state.cached(7000)==1 && n==1);
    input=dock;
    assert(!step(7750) && state.cached(7750)==1 && n==1);
    input=battery;
    assert(!step(8500) && state.cached(8500)==-1 && n==1);
    input=usb; assert(!step(9250) && state.cached(9250)==-1 && n==1);
    input=battery; assert(!step(10000) && n==1);
    readError=-EBUSY;
    assert(step(11000)==-EBUSY && state.cached(11000)==-1 && n==1);
    readError=0; assert(!step(12000) && n==1);
    notifyError=-EIO;
    assert(step(13000)==-EIO && state.cached(13000)==-1 && state.sent==1 && n==1);
    notifyError=0;
    assert(!step(14000) && !step(15000) && state.cached(15000)==0 && n==2 && !events[1]);
    input=usb;
    for (unsigned v=1;v<=255;++v) {
        input.boost=v;
        assert(Sync::path(input)==-1);
    }
    input=usb; input.source.usb=0x91;
    assert(step(16000)==-EIO && state.cached(16000)==-1 && n==2);
    input=usb; input.source.chgr|=8;
    assert(step(17000)==-EIO && n==2);
    input=usb; delay=800;
    assert(step(18000)==-EIO && n==2);
    delay=0;
    assert(!step(20000) && !step(19000) && state.cached(19000)==-1 && n==2);
    assert(!step(21000) && state.cached(21000)==1 && n==3 && events[2]==1);
    assert(state.cached(20000)==-1);
    state={}; input=battery;
    assert(!step(0) && !step(1000) && n==4 && !events[3]);
}

// A timed-out operation may complete later. The lease must stay retired.
void timeoutLast() {
    Bus bus;
    bus.errorAt = total - 1;
    bus.error = 1;
    rejected(bus.run());
    assert(bus.calls == total);
    Bus fresh;
    rejected(fresh.run());
    assert(!fresh.calls);
    nx_usb::ObserverGuard other;
    assert(!other.ready());
}
} // namespace

int main(int argc,char **argv) {
    if (argc==2) { usbSupply::timeout(unsigned(atoi(argv[1]))); return 0; }
    usbSupply::check();
    acSync();
    capture();
    topology();
    faults();
    decode();
    timeoutLast();
    return 0;
}
