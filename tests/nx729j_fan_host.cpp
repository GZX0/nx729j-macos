// SPDX-License-Identifier: BSD-2-Clause-Patent
#define NX729J_WCN 1
#include "../package/NxFanSense.h"
#include "../package/TouchBoard.h"
#include <assert.h>
#include <string.h>

using namespace nx_fan;
uint32_t nx_usb::ObserverGuard::state = 0;
static_assert(tachAddress == TB_TLMM_BASE + 174u * TB_GPIO_STRIDE, "wrong TLMM pin");

// This mock cannot write. Any extra read, including a status/IRQ read, fails.
struct Bus {
    bool mapped;
    uint32_t first, io, last;
    unsigned opened = 0, closed = 0, reads = 0;
};
static Bus bus;
struct Pin {
    bool open(uint64_t pa) {
        assert(pa == 0x0f1ae000 && !bus.opened);
        ++bus.opened;
        return bus.mapped;
    }
    uint32_t read(unsigned offset) const {
        assert(bus.mapped && bus.opened && !bus.closed);
        const unsigned i = bus.reads++;
        if (i == 0) { assert(offset == 0); return bus.first; }
        const bool eligible = bus.first == 0x1c3 || bus.first == 0x19c3;
        if (i == 1 && eligible) { assert(offset == 4); return bus.io; }
        assert(offset == 0 && i == (eligible ? 2u : 1u));
        return bus.last;
    }
    ~Pin() { ++bus.closed; }
};

static void check(Bus fixture, unsigned reads, const char *expectedText, Pwm pwm = {}) {
    bus = fixture;
    Snapshot sample = nx_fan::sample<Pin>(pwm);
    assert(bus.opened == 1 && bus.closed == 1 && bus.reads == reads);
    char text[96] = "old snapshot";
    const int n = sample.report(text, sizeof text);
    if (expectedText) {
        assert(n == int(strlen(expectedText)) && !strcmp(text, expectedText));
        assert(sample.report(text, n + 1) == n && !strcmp(text, expectedText));
        assert(sample.report(text, n) == -EOVERFLOW && text[0] == 0);
    } else {
        assert(n == -EIO && text[0] == 0);
    }
}

// No PMIC writer. Exact register and APID checks catch any extra access.
struct Wire {
    uint32_t core[0x3000/4]{}, cfg[0x4000/4]{};
    br_arbiter arb{core,cfg,0};
    unsigned calls=0, errorAt=99, mutateAt=99;
    int error=2;
    uint8_t bytes[20]{};
    bool disabled=false;
    Wire() {
        core[0]=0x70000001; core[BR_FEATURES/4]=768;
        core[BR_APID_MAP/4]=0x10100;
        core[BR_APID_MAP/4+767]=0x1eb00;
        const uint8_t pass[]={0x51,0x49,0x13,0x0c,0xa4,0x03,0x20,128,0,0xa4};
        for (unsigned i=0; i<20; ++i) bytes[i]=pass[i%10];
    }
    Lpg run() {
        calls=0;
        return sampleLpg(arb,[&](int id, uint8_t offset, uint8_t *out){
            nx_usb::ObserverGuard nested;
            assert(!nested.ready());
            constexpr unsigned offsets[]={4,5,4,5,0x46,0x41,0x42,0x44,0x45,0x46};
            unsigned slot=calls%(disabled ? 5 : 10);
            assert(calls < (disabled ? 10u : 20u) && offset==offsets[slot]);
            assert(id==(slot<2 ? 0 : 767));
            const unsigned n=calls++;
            if (n==errorAt) return error;
            if (n==mutateAt) cfg[BR_CNFG_OWNER/4+767]^=1;
            *out=bytes[(disabled && n>=5) ? n+5 : n];
            return 0;
        });
    }
};

struct FanRoute {
    Wire wire;
    unsigned calls=0, fail=99, mutate=99;
    uint8_t bytes[22]{};
    FanRoute() {
        wire.core[BR_APID_MAP/4+22]=0x19000;
        constexpr uint8_t pass[]={0x51,0x49,0x10,0x12,1,0,5,0,0x82,1,0x80};
        for (unsigned i=0;i<22;++i) bytes[i]=pass[i%11];
    }
    Lpg::Route run() {
        calls=0;
        return sampleRoute(wire.arb,[&](int id, uint8_t reg, uint8_t *out) {
            nx_usb::ObserverGuard nested;
            assert(!nested.ready());
            const unsigned i=calls++, j=i%11;
            assert(i<22 && id==(j<2?0:22));
            assert(reg==(j<4 ? 4+(j&1) : 0x40+j-4));
            if (i==fail) return wire.error;
            if (i==mutate) wire.cfg[22]^=1;
            *out=bytes[i];
            return 0;
        });
    }
};

static void checkRoute() {
    FanRoute r;
    auto lpg=r.wire.run();
    lpg.route=r.run();
    assert(lpg.route.func1() && r.calls==22);
    char text[512];
    auto pin=decode(0x801,0,0x801);
    int n=pin.report(text,sizeof text,{},lpg);
    assert(n>0 && strstr(text,"rpm=na") && strstr(text,"pmgpio9=2 subtype=12 ctrl=01/00/05/00/82/01/80 func1=1 route_match=1"));
    assert(pin.report(text,n,{},lpg)==-EOVERFLOW && !*text);
    const unsigned fields[]={4,5,7,8,9,10};
    for (auto j:fields) {
        FanRoute other;
        other.bytes[j]=other.bytes[j+11]=j==7?128:j==9?16:j==5?1:0;
        auto sample=other.run();
        assert(sample.state==Lpg::Ok && !sample.func1());
    }
    for (unsigned i=0;i<22;++i) {
        FanRoute changed;
        changed.mutate=i;
        assert(changed.run().state==Lpg::Changed && changed.calls==i+1);
        FanRoute denied;
        denied.fail=i;
        lpg.route=denied.run();
        assert(lpg.route.state==Lpg::Denied && denied.calls==i+1 && !lpg.route.func1());
        assert(pin.report(text,sizeof text,{},lpg)>0 && strstr(text,"pmgpio9=-4 func1=na") && !strstr(text,"ctrl="));
        FanRoute invalid;
        invalid.bytes[i]=0xff;
        assert(invalid.run().state==Lpg::Invalid && invalid.calls==i+1);
        FanRoute mismatch;
        mismatch.bytes[i]^=1;
        assert(mismatch.run().state<0);
    }
    FanRoute wrong;
    wrong.bytes[3]=0x09;
    assert(wrong.run().state==Lpg::Identity && wrong.calls==4);
    FanRoute duplicate;
    duplicate.wire.core[BR_APID_MAP/4+23]=0x19000;
    assert(duplicate.run().state==Lpg::Mapping && !duplicate.calls);
    FanRoute timeout;
    timeout.wire.error=1;
    timeout.fail=7;
    assert(timeout.run().state==Lpg::Timeout && timeout.calls==8);
    assert(timeout.run().state==Lpg::Busy && !timeout.calls);
    // The fake bus alone is reset between independent timeout scenarios.
}
static void checkLpg() {
    Wire wire;
    { nx_usb::ObserverGuard held;
      assert(held.ready() && wire.run().state==Lpg::Busy && wire.calls==0); }
    auto s=wire.run();
    assert(s.state==Lpg::Ok && s.control.enabled()==1 && wire.calls==20);
    assert(s.dutyBp==5020 && s.periodNs==39844);
    char text[512];
    const auto pin=decode(0x801,0,0x801);
    int n=pin.report(text,sizeof text,{},s);
    assert(n>0 && strstr(text,"level=na pwm_en=1 rpm=na lpg=2 kind=130c duty_bp=5020 period_ns=39844"));
    assert(strstr(text,"timer_match=na enable=a4 timing=03/20/0080"));
    assert(pin.report(text,n,{},s)==-EOVERFLOW && !*text);
    wire.bytes[3]=wire.bytes[13]=0xb;
    wire.bytes[5]=wire.bytes[15]=7;
    s=wire.run();
    assert(s.state==Lpg::Ok && s.dutyBp==2505);
    wire.disabled=true;
    wire.bytes[4]=wire.bytes[14]=4;
    s=wire.run();
    assert(s.state==Lpg::Ok && s.control.enabled()==0 && !s.periodNs && wire.calls==10);
    assert(pin.report(text,sizeof text,{},s)>0 && strstr(text,"pwm_en=0") && strstr(text,"duty_bp=na"));
    wire.bytes[14]=0x84;
    assert(wire.run().state==Lpg::Changed && wire.calls==10);
    for (unsigned i=0; i<20; ++i) {
        Wire fail;
        fail.errorAt=i;
        auto denied=fail.run();
        assert(denied.state==Lpg::Denied && fail.calls==i+1 && !denied.control.valid);
        assert(pin.report(text,sizeof text,{},denied)>0 && strstr(text,"pwm_en=na") && strstr(text,"duty_bp=na"));
        Wire changed;
        changed.mutateAt=i;
        assert(changed.run().state==Lpg::Changed && changed.calls==i+1);
        Wire mismatch;
        mismatch.bytes[i]^=1;
        assert(mismatch.run().state<0);
        if (i<4) assert(mismatch.calls<=4);
    }
    Wire absent;
    absent.core[BR_APID_MAP/4]=0;
    assert(absent.run().state==Lpg::Mapping && !absent.calls);
    Wire duplicate;
    duplicate.core[BR_APID_MAP/4+10]=0x1eb00;
    assert(duplicate.run().state==Lpg::Mapping && !duplicate.calls);
    Wire foreign;
    foreign.arb.ee=1;
    assert(foreign.run().state==Lpg::Layout && !foreign.calls);
    for (unsigned i=4; i<9; ++i) {
        Wire invalid;
        invalid.bytes[i]=invalid.bytes[i+10]=0xff;
        if (i==7) invalid.bytes[8]=invalid.bytes[18]=1;
        assert(invalid.run().state==Lpg::Invalid);
    }
    Wire timeout;
    timeout.errorAt=8; timeout.error=1;
    assert(timeout.run().state==Lpg::Timeout && timeout.calls==9);
    Wire retired;
    assert(retired.run().state==Lpg::Busy && !retired.calls);
}
struct SupplyObserver {
    Wire w;
    unsigned reads=0, fail=99, change=99;
    uint8_t b[20]{};
    SupplyObserver(unsigned mv=2800,uint8_t enable=0x80,uint8_t status=0x80) {
        w.core[BR_APID_MAP/4+398]=0x1d000;
        uint8_t pass[]={0x51,0x49,4,0x91,status,enable,uint8_t(mv),uint8_t(mv>>8),enable,status};
        for (unsigned i=0;i<20;++i) b[i]=pass[i%10];
    }
    Lpg::Rail run() {
        reads=0;
        return sampleRail(w.arb,[&](int id,uint8_t reg,uint8_t *v) {
            nx_usb::ObserverGuard concurrent;
            assert(!concurrent.ready());
            constexpr uint8_t offsets[]={4,5,4,5,8,0x46,0x40,0x41,0x46,8};
            const unsigned i=reads++;
            assert(i<20 && id==(i%10<2 ? 0 : 398) && reg==offsets[i%10]);
            if (i==fail) return w.error;
            if (i==change) w.cfg[398]^=1;
            *v=b[i];
            return 0;
        });
    }
};
static void checkSupply() {
    const auto tach=decode(0x801,0,0x801);
    FanRoute route;
    Lpg lpg=route.wire.run();
    lpg.route=route.run();
    char text[512]{};
    for (unsigned i=0;i<=255;++i) {
        unsigned mv=1504+8*i;
        SupplyObserver o(mv);
        auto r=o.run();
        assert(r.state==Lpg::Ok && r.requestMv==mv && r.ready()==1 && o.reads==20);
        lpg.rail=r;
        int n=tach.report(text,sizeof text,{},lpg);
        assert(n>0 && n==int(strlen(text)) && strstr(text,"ready=1 shared=1 applied=0") &&
               strstr(text,"rpm=na") && strstr(text,"l16b=2 ldo_sub=91"));
        if (mv==3312) assert(strstr(text,"request_mv=3312 "));
        if (mv==2800) assert(strstr(text,"request_mv=2800 "));
        assert(tach.report(text,n,{},lpg)==-EOVERFLOW && !*text);
    }
    for (unsigned i=0;i<256;++i) {
        SupplyObserver o;
        o.b[3]=o.b[13]=uint8_t(i);
        bool known=(i>=99&&i<=102)||(i>=122&&i<=125)||(i>=144&&i<=147)||i==179;
        auto r=o.run();
        assert((r.state==Lpg::Ok)==known && o.reads==(known?20u:4u));
    }
    assert(SupplyObserver(0,0,0).run().ready()==0);
    assert(SupplyObserver(2800,0,0).run().ready()==0);
    assert(SupplyObserver(2800,0x80,0).run().ready()<0);
    assert(SupplyObserver(2800,0,0x80).run().ready()<0);
    assert(SupplyObserver(2800,0x80,0xa0).run().ready()<0);
    assert(SupplyObserver(2800,0x81).run().ready()<0);
    const unsigned invalidMv[]={0,1503,2801,3552,32768};
    for (auto mv: invalidMv) {
        SupplyObserver o(mv);
        assert(o.run().state==Lpg::Invalid && o.reads==10);
    }
    for (unsigned i=0; i<20; ++i) {
        SupplyObserver a;
        a.fail=i;
        lpg.rail=a.run();
        assert(lpg.rail.state==Lpg::Denied && a.reads==i+1);
        assert(tach.report(text,sizeof text,{},lpg)>0 && strstr(text,"l16b=-4 ") &&
               !strstr(text,"request_mv=") && strstr(text,"ready=na"));
        SupplyObserver b;
        b.change=i;
        assert(b.run().state==Lpg::Changed && b.reads==i+1);
        SupplyObserver c;
        c.b[i]^=i%10==6?8:1;
        assert(c.run().state!=Lpg::Ok);
    }
    SupplyObserver absent;
    absent.w.core[BR_APID_MAP/4+398]=0;
    assert(absent.run().state==Lpg::Mapping && !absent.reads);
    SupplyObserver amb;
    amb.w.core[BR_APID_MAP/4+390]=0x1d000;
    assert(amb.run().state==Lpg::Mapping && !amb.reads);
    SupplyObserver timeout;
    timeout.w.error=1; timeout.fail=8;
    assert(timeout.run().state==Lpg::Timeout && timeout.reads==9);
    assert(timeout.run().state==Lpg::Busy && !timeout.reads);
    assert(route.run().state==Lpg::Busy && !route.calls);
}
// Send real driver records to the desktop decoder, including observations
// from each part of the chain where there is no reliable next component.
static void records() {
    char line[512]{};
    const auto pin=decode(0x801,0,0x801);
    auto emit=[&](const Lpg &lpg) {
        const int n=pin.report(line,sizeof line,{},lpg);
        assert(n>0 && n<512 && n==int(strlen(line)));
        puts(line);
    };
    emit({});
    for (unsigned i=0; i<20; ++i) {
        Wire w;
        w.errorAt=i;
        emit(w.run());
    }
    for (unsigned kind=0x130b;kind<=0x130c;++kind) {
        for (unsigned grade=0;grade<=5;++grade) {
            const auto p=program(kind,grade);
            FanRoute f;
            for (unsigned pass=0;pass<20;pass+=10) {
                auto *v=f.wire.bytes+pass;
                v[3]=uint8_t(kind);
                v[5]=p.clock;
                v[6]=p.divider;
                v[7]=uint8_t(p.ticks);
                v[8]=uint8_t(p.ticks>>8);
            }
            auto lpg=f.wire.run();
            assert(lpg.match==int(grade));
            lpg.route=f.run();
            lpg.rail=SupplyObserver(grade?3312:0,grade?128:0,grade?128:0).run();
            emit(lpg);
        }
    }
    FanRoute f;
    auto lpg=f.wire.run();
    lpg.route={Lpg::Denied};
    emit(lpg);
    lpg.route=f.run();
    lpg.rail={Lpg::Timeout};
    emit(lpg);
    lpg.rail=SupplyObserver(2800,128,0).run();
    emit(lpg);
    constexpr unsigned idleControls[]={0,0x80,0x82};
    for (unsigned v : idleControls) {
        f.wire.disabled=true;
        f.wire.bytes[4]=f.wire.bytes[14]=uint8_t(v);
        auto idle=f.wire.run();
        idle.route=lpg.route;
        idle.rail=lpg.rail;
        emit(idle);
    }
    // 9def95e, read-only replay. An enabled PMIC GPIO and a programmed
    // 2.8 V selector do not mean a routed PWM or an active supply.
    constexpr uint8_t gpio9[]={0x51,0x49,0x10,0x13,0,0,4,0,0,1,0x80};
    for (unsigned i=0;i<22;++i) f.bytes[i]=gpio9[i%11];
    f.wire.bytes[3]=f.wire.bytes[13]=0x0b;
    f.wire.bytes[4]=f.wire.bytes[14]=0;
    auto real=f.wire.run();
    real.route=f.run();
    SupplyObserver rail(2800,0,3);
    rail.b[3]=rail.b[13]=0x93;
    real.rail=rail.run();
    emit(real);
    assert(!strcmp(line,"FAN st=egpio cfg=00000801 end=00000801 level=na pwm_en=0 rpm=na"
        " lpg=2 kind=130b duty_bp=na period_ns=na enable=00"
        " pmgpio9=2 subtype=13 ctrl=00/00/04/00/00/01/80 func1=0 route_match=0"
        " l16b=2 ldo_sub=93 status=03 en_ctl=00 request_mv=2800 ready=0 shared=1 applied=0"));
}
static void bracketOwner() {
    struct HeldPin : Pin {
        uint32_t read(unsigned off) const {
            if (bus.reads<3) return Pin::read(off);
            // Exactly one CONFIG check after the LPG observation.
            assert(!off && bus.reads++==3 && !bus.closed);
            return bus.last;
        }
    };
    char text[256];
    auto run=[&](unsigned end,bool revoke,bool change=false) {
        bus={true,expected,1,change ? 0x801u : expected};
        bool allowed=true;
        auto ready=[&] { return allowed; };
        auto observer=[&](Lpg *lpg,decltype(ready) ok) {
            assert(!change && ok() && bus.reads==3 && !bus.closed);
            bus.last=end;
            allowed=!revoke;
            *lpg={Lpg::Mapping,0x101};
            return 0;
        };
        const int n=observe<HeldPin>(text,sizeof text,ready,observer);
        assert(bus.closed==1 && bus.reads==(revoke || change ? 3u : 4u));
        return n;
    };
    assert(run(expected,false)>0 && strstr(text,"level=1") && strstr(text,"lpg=-2"));
    assert(run(0x801,false)>0 && strstr(text,"st=changed") && strstr(text,"level=na") && !strstr(text,"lpg="));
    assert(run(0x801,false,true)>0 && strstr(text,"st=changed") && !strstr(text,"lpg="));
    assert(run(~0u,false)==-EIO && !*text);
    assert(run(0x801,true)==-EBUSY && !*text);
}

int main(int argc, char **) {
    if (argc==4) { records(); return 0; }
    if (argc>2) { checkSupply(); return 0; }
    if (argc>1) { checkRoute(); return 0; }
    bracketOwner();
    checkLpg();
    assert((tb_pin_cfg(0, 7) | 3u) == expected);
    check({false, 0, 0, 0}, 0, nullptr);
    check({true, ~0u, 1, ~0u}, 1, nullptr);
    check({true, expected, 1, ~0u}, 3, nullptr);
    check({true, expected, ~0u, expected}, 3, nullptr);
    check({true, expected, ~0u, 0x1c7}, 3, nullptr);
    check({true, expected, 4, expected}, 3, nullptr);
    check({true, expected, 2, expected}, 3, "FAN st=ok cfg=000001c3 end=000001c3 level=0 pwm_en=na rpm=na");
    check({true, expected, 3, expected}, 3, "FAN st=ok cfg=000001c3 end=000001c3 level=1 pwm_en=na rpm=na");
    check({true, 0, 0, 0}, 2, "FAN st=pull cfg=00000000 end=00000000 level=na pwm_en=na rpm=na");
    check({true, 0x1c7, 1, 0x1c7}, 2, "FAN st=mux cfg=000001c7 end=000001c7 level=na pwm_en=na rpm=na");
    check({true, 0x3c3, 1, 0x3c3}, 2, "FAN st=output cfg=000003c3 end=000003c3 level=na pwm_en=na rpm=na");
    check({true, 0x1c0, 1, 0x1c0}, 2, "FAN st=pull cfg=000001c0 end=000001c0 level=na pwm_en=na rpm=na");
    check({true, 0x083, 1, 0x083}, 2, "FAN st=drive cfg=00000083 end=00000083 level=na pwm_en=na rpm=na");
    check({true, 0x9c3, 1, 0x9c3}, 2, "FAN st=egpio cfg=000009c3 end=000009c3 level=na pwm_en=na rpm=na");
    check({true, expected, 1, 0x9c3}, 3, "FAN st=changed cfg=000001c3 end=000009c3 level=na pwm_en=na rpm=na");
    check({true, 0x3c3, 1, expected}, 2, "FAN st=changed cfg=000003c3 end=000001c3 level=na pwm_en=na rpm=na");
    check({true, 0x19c3, 1, 0x19c3}, 3, "FAN st=ok cfg=000019c3 end=000019c3 level=1 pwm_en=na rpm=na");
    check({true, 0x19c3, 1, 0x1c3}, 3, "FAN st=changed cfg=000019c3 end=000001c3 level=na pwm_en=na rpm=na");
    check({true, 0x11c3, 1, 0x11c3}, 2, "FAN st=unknown cfg=000011c3 end=000011c3 level=na pwm_en=na rpm=na");
    check({true, 0x39c3, 1, 0x39c3}, 2, "FAN st=pull cfg=000039c3 end=000039c3 level=na pwm_en=na rpm=na");
    // Previously all three displayed the same low ten bits: 001.
    check({true, 0x801, 1, 0x801}, 2, "FAN st=egpio cfg=00000801 end=00000801 level=na pwm_en=na rpm=na");
    check({true, 0x1801, 1, 0x1801}, 2, "FAN st=pull cfg=00001801 end=00001801 level=na pwm_en=na rpm=na");
    check({true, 0x80000001, 1, 0x80000001}, 2, "FAN st=unknown cfg=80000001 end=80000001 level=na pwm_en=na rpm=na");

    const Bus high{true, expected, 1, expected};
    check(high, 3, "FAN st=ok cfg=000001c3 end=000001c3 level=1 pwm_en=0 rpm=na", {true, 0x1eb, 0x46, 4, 4});
    check(high, 3, "FAN st=ok cfg=000001c3 end=000001c3 level=1 pwm_en=1 rpm=na", {true, 0x1eb, 0x46, 0x84, 0x84});
    const Pwm invalid[] = {
        {false, 0x1eb, 0x46, 0, 0}, {true, 0x0eb, 0x46, 0, 0}, {true, 0x190, 0x46, 0x80, 0x80},
        {true, 0x1eb, 0x45, 0, 0}, {true, 0x1eb, 0x46, 4, 0x84}, {true, 0x1eb, 0x46, 0xff, 0xff},
        {true, 0x1eb, 0x46, 0x86, 0x86}, {true, 0x1eb, 0x46, 0x184, 0x184}
    };
    for (const auto &pwm : invalid)
        check(high, 3, "FAN st=ok cfg=000001c3 end=000001c3 level=1 pwm_en=na rpm=na", pwm);
    for (unsigned cfg = 0; cfg < 65536; ++cfg) {
        const Snapshot s = decode(cfg, 1, cfg);
        const bool valid = cfg == 0x1c3 || cfg == 0x19c3;
        assert((s.state == State::Ok) == valid);
        assert(s.cfg == cfg && s.end == cfg && s.level == (valid ? 1 : -1));
    }
    const auto s = decode(expected, 1, expected);
    // These are synthetic edge counts with explicit calibration, never
    // inferred from a single logic level or an LPG enable bit.
    const TachWindow counted{true, expected, 200, 500000, 2, 24000};
    assert(counted.rpm(expected) == 12000 && counted.rpm(0x19c3) < 0);
    const TachWindow vendor{true,expected,200,500000,3,24000};
    assert(vendor.rpm(expected)==8000);
    const TachWindow large{true,expected,~0u-1,~0u-1,3,0x7fffffff};
    assert(large.rpm(expected)==20000000);
    char text[96];
    assert(s.report(text, sizeof text, counted) > 0 && strstr(text, " rpm=12000"));
    auto invalidPin = decode(0x9c3, 1, 0x9c3);
    assert(invalidPin.report(text, sizeof text, counted) > 0 && strstr(text, " rpm=na"));
    auto changed = decode(expected, 1, 0x19c3);
    assert(changed.report(text, sizeof text, counted) > 0 && strstr(text, " rpm=na"));
    const TachWindow failed[] = {
        {}, {false, expected, 200, 500000, 2, 24000}, {true, expected, 0, 500000, 2, 24000},
        {true, expected, 200, 0, 2, 24000}, {true, expected, 200, 499999, 2, 24000},
        {true, expected, 200, 500000, 0, 24000}, {true, expected, 200, 500000, 4, 24000},
        {true, expected, 200, 500000, 2, 0}, {true, expected, 401, 500000, 2, 24000},
        {true, expected, ~0u, 500000, 2, 24000}, {true, expected, 200, ~0u, 2, 24000},
        {true, expected, ~0u - 1, 500000, 2, 0x7fffffff}, {true, 0x801, 200, 500000, 2, 24000}
    };
    for (const auto &window : failed) {
        assert(window.rpm(window.cfg) < 0);
        assert(s.report(text, sizeof text, window) > 0 && strstr(text, " rpm=na"));
    }
    const TachWindow rounded{true, 0x19c3, 201, 705000, 2, 24000};
    assert(rounded.rpm(0x19c3) == 8553);
    char tiny[] = "x";
    assert(s.report(nullptr, 1) == -EINVAL);
    assert(s.report(tiny, 0) == -EINVAL && tiny[0] == 'x');
    assert(s.report(tiny, 1) == -EOVERFLOW && tiny[0] == 0);
    return 0;
}
