// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-only SDAM mock. Abort on any access outside immediate channel zero.
#include "NxAdcConvert.h"
#include "ShengAdc5Gen3.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nx_adc;
using R=Reading;
constexpr Input all[]={Input::Xo,Input::Skin,Input::Flash,Input::Wlan,
                       Input::Pa1,Input::RearTof,Input::Usb,Input::Wls,
                       Input::PmkDie,Input::PmDie,Input::PmBDie,Input::PmBLiteDie,
                       Input::VscDie,Input::VsdDie,Input::VseDie,Input::VsgDie,Input::VeDie,
                       Input::PmVph,Input::PmBVph,Input::PmBVbatSnsQbg};
constexpr unsigned ids[]={0x44,0x144,0x145,0x146,0x147,0x148,0x747,0x749,
                          0x003,0x103,0x703,0x718,0x203,0x303,0x403,0x603,0x503,
                          0x18e,0x78e,0x78f};
static_assert(sizeof(ids)/sizeof(*ids)==sizeof(all)/sizeof(*all));
Lease grant(Input input=Input::Skin) {
    Snapshot s{};
    s.state=Snapshot::Ok; s.owner=7; s.subtype=0x0a;
    s.bank[0].hs=s.bank[1].hs=1;
    return {9,input,s,true,true,true,true,true,true,true};
}
struct Bus {
    const Input input;
    unsigned calls=0,writes=0,readings=0,steps=0,holdsCount=0,lookups=0,stage=0;
    unsigned fail=0,revoke=0,stale=0,drift=0,variant=0,late=0;
    unsigned code=8192,checks=0;
    uint64_t time=100;
    bool blocked=false,other=false;
    uint8_t cfg[7]={7,0,5,0xa6,0x26,0x41,0x41};
    unsigned writeAt[5]{};
    explicit Bus(Input in=Input::Skin):input(in) {}
    bool holds(uint64_t key,Input vi) {
        assert(!blocked && key==9 && vi==input);
        ++holdsCount;
        if (revoke==holdsCount) { blocked=true; return false; }
        return true;
    }
    uint64_t nowUs() const { return time; }
    bool start(uint64_t key) {
        assert(!blocked && key==9);
        ++calls;
        if (calls==fail) { blocked=true; return false; }
        if (drift==calls) time=0;
        if (late==calls) time+=60001;
        return true;
    }
    bool delayUs(uint64_t k,unsigned us) {
        assert(us==100 && !other);
        if (!start(k)) return false;
        ++steps;
        if (variant!=1) time+=us;
        return true;
    }
    bool status(uint64_t k,unsigned page,Status &a) {
        assert(page==(other?page0:page1));
        if (!start(k)) return false;
        other=!other;
        a={1,0,0,0,0,0};
        if (other) {
            ++lookups;
            if (stale==lookups) a.high=2;
            return true;
        }
        ++checks;
        if (stage==0 && variant==2) a.eoc=1;
        if (stage==1 && variant==3) a.hs=0;
        if (stage==2) {
            if (!steps || variant==4) a={0x80,1,0,0,0,0};
            else if (steps==1) a={0,0,0,0,0,0};
            else a={1,0,1,0,0,1};
            if (variant==5) a.status=0x80;
            if (variant==6) a.low=1;
            if (variant==7) a.high=1;
            if (variant==8) a.eoc=3;
            if (variant==9) a.status=0x40;
            if (variant==10) a.hs=2;
            if (variant==11) a.request=2;
            if (variant==12 && readings) a.eoc=0;
            if (variant==13) a.status=0;
        }
        if (stage==5 && (steps==2 || variant==14)) a={0x80,1,1,0,0,1};
        if (stage==5 && variant==15 && steps>=4) a.status=0x80;
        return true;
    }
    bool read(uint64_t k,unsigned page,unsigned reg,uint8_t *data,unsigned n) {
        assert(page==page0 && !other);
        if (!start(k)) return false;
        if (stage<2) {
            assert(reg==0x4f && n==7);
            memcpy(data,cfg,7);
            if (stage==1 && variant==16) data[6]^=1;
            return true;
        }
        if (stage==2) {
            assert(reg==0x5c && n==2 && steps==2 && !readings);
            ++readings; data[0]=uint8_t(code); data[1]=uint8_t(code>>8);
            return true;
        }
        assert(stage==5 && reg==0x50 && n==1);
        data[0]=variant==17?0x80:0;
        return true;
    }
    bool write(uint64_t k,unsigned page,unsigned reg,const uint8_t *data,unsigned n) {
        assert(page==page0 && !other && writes<5);
        writeAt[writes++]=calls+1;
        if (!start(k)) return false;
        const unsigned regs[]={0x4f,0xe5,0x4b,0x50,0xe5};
        assert(reg==regs[stage] && n==(stage?1u:7u));
        if (!stage) {
            const unsigned mux=unsigned(input)&255;
            const bool absolute=mux<0x44 || mux==0x8e || mux==0x8f;
            const uint8_t cmd[]={uint8_t(unsigned(input)>>8),0x80,1,uint8_t(absolute?0xaa:0x9a),
                                 0xa0,uint8_t(unsigned(input)),uint8_t(absolute?0x40:0x42)};
            assert(!memcmp(data,cmd,7));
            memcpy(cfg,data,7);
        } else {
            assert(*data==(stage==3?0:1));
            if (stage>=2) assert(readings==1);
        }
        ++stage; return true;
    }
    R run() { return oneShot(*this,grant(input)); }
};
void failed(const R &r,R::Error error) {
    assert(!r.valid() && r.error==error && !r.value.valid() && !r.value.milliC);
    assert(!r.sensed.valid() && !r.sensed.microV && !unsigned(r.sensed.input));
    assert(r.touched==(r.retired || r.ownerRequired()));
}
void permits() {
    for (unsigned i=0;i<=0xffff;++i) {
        bool ntc=false,junction=false,rail=false;
        for (unsigned k=0;k<sizeof(ids)/sizeof(*ids);++k) {
            assert(unsigned(all[k])==ids[k]);
            if (i==ids[k]) (k<8?ntc:k<17?junction:rail)=true;
        }
        assert(thermistor(Input(i))==ntc && die(Input(i))==junction);
        assert(voltage(Input(i))==rail && convertVoltage(Input(i),8192).valid()==rail);
        assert(grant(Input(i)).valid()==(ntc || junction || rail));
    }
    Lease l=grant();
    bool *bits[]={&l.exclusive,&l.irqPairReserved,&l.otherClientsStopped,
                  &l.observerHeld,&l.configHeld,&l.tmDisabled,&l.awake};
    Bus b;
    for (auto bit:bits) {
        *bit=false; failed(oneShot(b,l),R::Denied); *bit=true;
    }
    l.input=Input(0x14d); failed(oneShot(b,l),R::Denied); l=grant();
    l.generation=0; failed(oneShot(b,l),R::Denied); l=grant();
    l.initial.subtype=255; failed(oneShot(b,l),R::Denied); l=grant();
    l.initial.state=Snapshot::Changed; failed(oneShot(b,l),R::Denied); l=grant();
    for (unsigned i=0;i<7;++i) {
        l.initial.owner=i; failed(oneShot(b,l),R::Denied);
    }
    for (unsigned i=0;i<2;++i) {
        l=grant(); l.initial.bank[i].request=1; failed(oneShot(b,l),R::Denied);
    }
    assert(!b.calls && !b.holdsCount);
}
void exercise() {
    for (auto input:all) {
        Bus b(input); const auto r=b.run();
        assert(r.valid());
        if (voltage(input)) {
            assert(!r.value.valid() && !r.value.milliC && r.sensed.valid());
            assert(r.sensed.input==input && r.sensed.microV==1594461);
        } else if (die(input)) {
            assert(!r.value.ohms && r.value.microV==531487 && r.value.milliC==-10236);
        } else {
            assert(r.value.ohms==100000 && !r.value.microV && r.value.milliC==25000);
        }
        assert(r.sensed.valid()!=r.value.valid());
        assert(!r.ownerRequired() && b.steps==4 && b.writes==5 && b.readings==1);
    }
    const unsigned bad[]={0,1,0x3fff,0x4000,0x8000,0xffff};
    for (auto input:all) for (unsigned code:bad) {
        if (voltage(input) && code && code<0x8000) continue;
        Bus b(input); b.code=code; auto r=b.run(); failed(r,R::Invalid);
        assert(r.retired && b.writes==5 && !r.ownerRequired());
    }
    Bus b; assert(b.run().valid());
    for (unsigned i=1;i<=b.holdsCount;++i) {
        Bus t; t.revoke=i; auto r=t.run(); failed(r,R::Revoked);
        assert(t.blocked && !r.retired && r.touched==bool(t.writes));
    }
    for (unsigned i=1;i<=b.calls;++i) {
        Bus t; t.fail=i; auto r=t.run(); failed(r,R::Io);
        assert(t.calls==i && !r.retired && r.ownerRequired()==(i>=b.writeAt[0]));
        Bus c; c.drift=i; failed(c.run(),R::Clock); assert(c.calls==i);
        Bus e; e.late=i; failed(e.run(),R::Timeout); assert(e.calls==i);
    }
    for (unsigned i=1;i<=b.lookups;++i) {
        Bus t; t.stale=i; auto r=t.run(); failed(r,R::Busy);
        assert(!r.retired && t.lookups==i);
    }
    for (unsigned i=0;i<7;++i) {
        Bus t; t.cfg[i]=255; failed(t.run(),i==1?R::Busy:R::Unexpected); assert(!t.writes);
    }
    for (unsigned i=1;i<=17;++i) {
        Bus t; t.variant=i;
        auto r=t.run();
        if (i==13) { assert(r.valid()); continue; }
        failed(r,i==1?R::Clock:i==2 || i==3?R::Busy:i==4 || i==14?R::Timeout:
               i==5 || i==15?R::Fault:i==12 || i>=16?R::Changed:R::Unexpected);
        assert(!r.retired && r.touched==bool(t.writes));
        assert(t.writes==(i==2?0u:i==3 || i==16?1u:i==14 || i==15 || i==17?5u:2u));
        if (i==4 || i==14) assert(t.steps==(i==4?149u:151u));
    }
}
void voltages() {
    constexpr Input rails[]={Input::PmVph,Input::PmBVph,Input::PmBVbatSnsQbg};
    for (auto input:rails) {
        assert(!convertVoltage(input,~0u).valid() && !convertVoltage(input,65536+8192).valid());
        Bus success(input); success.code=28900;
        assert(success.run().sensed.microV==5625000);
        for (unsigned i=1;i<=success.holdsCount;++i) {
            Bus b(input); b.revoke=i; failed(b.run(),R::Revoked);
        }
        for (unsigned i=1;i<=success.calls;++i) {
            Bus b(input); b.fail=i; failed(b.run(),R::Io);
        }
        Bus stale(input); stale.variant=12; failed(stale.run(),R::Changed);
        Bus busy(input); busy.variant=2; failed(busy.run(),R::Busy);
        assert(!busy.writes && !busy.readings);
    }
    for (unsigned i=0;i<=65535;++i) {
        printf("%u",i);
        for (auto input:rails) {
            const auto v=convertVoltage(input,i);
            assert(v.valid()==bool(i && i<0x8000));
            assert(v.input==(v.valid()?input:Input{}));
            printf(" %u",v.microV);
        }
        printf("\n");
    }
}
void temperatures() {
    assert(!convert(~0u).valid() && !convert(65536+8192).valid());
    assert(qcom_adc7_code_to_q10(1,nullptr)==-22);
    for (unsigned i=0;i<=65535;++i) {
        int32_t old=0;
        const int err=sheng_adc5_code_to_temp_mc(uint16_t(i),&old);
        auto t=convert(i);
        if (i>=16384) { assert(!t.valid() && err==-22); continue; }
        assert(!err);
        printf("%u %d %u %d\n",i,int(old),t.ohms,int(t.milliC));
    }
}
void junctions() {
    assert(!convertDie(~0u).valid() && !convertDie(65536+8192).valid());
    for (const auto &p:dieCurve) {
        const auto t=interpolateDie(p.microV);
        assert(t.valid() && !t.ohms && t.microV==p.microV && t.milliC==p.milliC);
    }
    assert(!interpolateDie(433699).valid() && !interpolateDie(857301).valid());
    for (unsigned i=0;i<=65535;++i) {
        auto t=convertDie(i);
        assert(!t.ohms && t.valid()==bool(t.microV));
        printf("%u %u %d\n",i,t.microV,int(t.milliC));
    }
}
} // namespace
int main(int argc,char **argv) {
    permits();
    exercise();
    if (argc==2 && !strcmp(argv[1],"die")) junctions();
    else if (argc==2 && !strcmp(argv[1],"voltage")) voltages();
    else temperatures();
}
