// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic PMK8550. Every transaction must match this exact read list.
#include "NxAdc.h"
#include "NxBcl.h"
#include "NxPmicAlarm.h"
#include "NxScpq.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t nx_usb::ObserverGuard::state=0;

namespace {
using S=nx_adc::Snapshot;
constexpr unsigned pages[]={1,0x90,0x91};
constexpr int ids[]={0,450,767};
struct Byte { unsigned page; uint8_t offset,value; };
constexpr Byte reads[]={
    {0,4,0x51},{0,5,0x4a},{1,4,0x2e},{1,5,7},{2,4,0x2e},{2,5,7},
    {1,0x45,1},{1,0xe5,0},{1,0x46,0},{1,0x48,0},{1,0x49,0},{1,0x4a,0},
    {2,0x45,0},{2,0xe5,1},{2,0x46,0x86},{2,0x48,1},{2,0x49,0},{2,0x4a,0},
    {2,0x4a,0},{2,0x49,0},{2,0x48,1},{2,0x46,0x86},{2,0xe5,1},{2,0x45,0},
    {1,0x4a,0},{1,0x49,0},{1,0x48,0},{1,0x46,0},{1,0xe5,0},{1,0x45,1},
    {2,4,0x2e},{2,5,7},{1,4,0x2e},{1,5,7},{0,4,0x51},{0,5,0x4a}
};
constexpr unsigned count=sizeof reads/sizeof *reads;
static_assert(count==36);
constexpr char expected[]="ADC st=2 pmk=514a sdam=2e07 owner=5 bank0=01/00/00/00/00/00 "
                          "bank1=00/01/86/01/00/00 flags=0/f applied=0";
constexpr Byte triggerReads[]={
    {0,4,0x51},{0,5,0x49},{1,4,4},{1,5,179},{1,8,0x87},{1,0x46,0x80},
    {1,0x40,0x90},{1,0x41,11},{1,0x42,0x90},{1,0x43,11},{1,0x46,0x80},{1,8,0x87},
    {1,5,179},{1,4,4},{0,5,0x49},{0,4,0x51}
};
struct Bus {
    bool sar=false;
    void trigger() {
        sar=true;
        map(0)=0x10100;
        map(1)=0x1c900;
        for (unsigned i=0;i<32;++i) values[i]=triggerReads[i<16?i:31-i].value;
    }
    uint32_t core[0x3000/4]{},cfg[0x4000/4]{},obs[0x6000/4]{};
    br_arbiter arb{core,cfg,0};
    unsigned calls=0,fail=count,abortAt=count+1,tamper=count,page=0,mode=0;
    int code=2;
    uint8_t values[count]{};
    uint32_t &map(unsigned i) { return core[BR_APID_MAP/4+ids[i]]; }
    uint32_t &owner(unsigned i) { return cfg[BR_CNFG_OWNER/4+ids[i]]; }
    Bus() {
        core[0]=0x70000001;
        core[BR_FEATURES/4]=768;
        for (unsigned i=0;i<3;++i) map(i)=pages[i]<<8;
        owner(1)=1;
        for (unsigned i=0;i<count;++i) values[i]=reads[i].value;
    }
    int read(int id,uint8_t off,uint8_t *dst) {
        nx_usb::ObserverGuard guard;
        assert(!guard.ready() && calls<count && dst);
        const unsigned i=calls++;
        if (sar) {
            assert(i<32);
            const auto &access=triggerReads[i<16?i:31-i];
            assert(id==ids[access.page] && off==access.offset);
        } else assert(id==ids[reads[i].page] && off==reads[i].offset);
        if (i==fail) return code;
        *dst=values[i];
        if (i==tamper) {
            if (mode==0) map(page)^=1<<8;
            if (mode==1) owner(page)^=1;
            if (mode==2) core[BR_FEATURES/4]^=1;
            if (mode==3) core[BR_APID_MAP/4+5]=pages[page]<<8;
        }
        return 0;
    }
    S run() {
        calls=0;
        return nx_adc::sample(arb,[&](int id,uint8_t off,uint8_t *dst){return read(id,off,dst);},
                              [&](){return calls<abortAt;});
    }
};
void rejected(const S &s,int state) {
    assert(s.state==state && !s.owner && !s.subtype);
    for (const auto &b:s.bank) assert(!b.hs && !b.request && !b.status && !b.low && !b.high && !b.eoc);
    char out[128];
    assert(s.format(out,sizeof out,snprintf)>0 && !strstr(out,"bank") && strstr(out,"applied=0"));
}
void basic() {
    Bus b;
    {
        nx_usb::ObserverGuard guard;
        assert(guard.ready());
        rejected(b.run(),S::Busy); assert(!b.calls);
    }
    char out[512];
    const auto s=b.run();
    assert(s.state==S::Ok && s.owner==5 && b.calls==count);
    assert(s.bank[0].quiescent() && !s.bank[1].quiescent());
    assert(s.format(out,sizeof out,snprintf)==int(sizeof expected)-1 && !strcmp(out,expected));
    for (unsigned n=1;n<sizeof expected;++n) assert(s.format(out,n,snprintf)==-1 && !*out);
    assert(s.format(nullptr,0,snprintf)==-1);
    for (unsigned i=0;i<=255;++i) {
        nx_adc::Status st{1,0,uint8_t(i),0,0,0};
        assert(st.statusClass()==((i&128?2u:0u)|(i&1?4u:0u)|(i&126?8u:0u)));
        assert(st.quiescent()==(i==0));
    }
    for (unsigned j=0;j<6;++j) {
        uint8_t v[6]={1,0,0,0,0,0}; v[j]^=1;
        nx_adc::Status st{}; st.assign(v);
        assert(st.statusClass()==(j<2?1u:4u));
    }
    for (unsigned mask=0;mask<8;++mask) {
        for (unsigned k=0;k<3;++k) b.owner(k)=mask&(1u<<k)?0:2;
        auto sample=b.run(); assert(sample.state==S::Ok && sample.owner==mask && b.calls==count);
    }
    b.arb.ee=1; rejected(b.run(),S::Layout); assert(!b.calls);
    b.arb.ee=0; b.core[0]=~0u; rejected(b.run(),S::Layout); assert(!b.calls);
    b.core[0]=0x70000001; b.arb.cnfg=nullptr; rejected(b.run(),S::Layout); assert(!b.calls);
}
void faults() {
    for (unsigned i=0;i<=count;++i) {
        Bus b; b.abortAt=i; rejected(b.run(),S::Busy); assert(b.calls==i);
        if (i==count) break;
        b.abortAt=count+1;
        b.fail=i; auto denied=b.run(); rejected(denied,S::Denied);
        assert(b.calls==i+1 && denied.page==pages[reads[i].page] && denied.reg==reads[i].offset);
        b.fail=count;
        b.values[i]=255; rejected(b.run(),S::Invalid); assert(b.calls==i+1);
        b.values[i]=reads[i].value^1;
        const bool sub=i==31 || i==33;
        rejected(b.run(),(i<6 || (i>=30 && !sub))?S::Identity:S::Changed);
        b.values[i]=reads[i].value;
        for (unsigned page=0;page<3;++page) {
            for (unsigned mode=0;mode<3;++mode) {
                b.tamper=i; b.page=page; b.mode=mode;
                rejected(b.run(),S::Changed); assert(b.calls==i+1);
                b.map(page)=pages[page]<<8;
                b.owner(page)=page==1;
                b.core[BR_FEATURES/4]=768;
            }
        }
    }
    for (unsigned page=0;page<3;++page) {
        Bus b;
        b.map(page)=0; rejected(b.run(),S::Mapping); assert(!b.calls);
        b.map(page)=pages[page]<<8; b.owner(page)=~0u; rejected(b.run(),S::Mapping); assert(!b.calls);
        b.owner(page)=0;
        b.page=page; b.mode=3; b.tamper=count-1;
        rejected(b.run(),S::Changed); assert(b.calls==count);
        rejected(b.run(),S::Mapping); assert(!b.calls);
    }
}

// Exercise the real window bridge with no SPMI hardware.
Bus *bus;
bool awake=true,touch=true,dma=true;
unsigned nxWcnStackStarted=1,opened=0,active=0,stop=0,reason=0;
bool nx_touch_supply_ready() { return touch; }
namespace nx_wcn_dma { bool ready() { return dma; } }
using IOOptionBits=unsigned;
enum { kIOMapReadOnly=1,kIOMapInhibitCache=2 };
constexpr uint64_t kSpmiCore=0xc400000,kSpmiCnfg=0xc42d000,kSpmiObs=0xc440000;
struct Map { unsigned bytes; unsigned getLength() const { return bytes; } } maps[3];
struct Window { Map *map; volatile uint32_t *va; };
bool mapWindow(Window &w,uint64_t pa,unsigned bytes,unsigned flags) {
    const uint64_t addr[]={kSpmiCore,kSpmiCnfg,kSpmiObs};
    const unsigned lengths[]={0x3000,0x4000,0x6000};
    uint32_t *ptr[]={bus->core,bus->cfg,bus->obs};
    const unsigned i=opened++;
    assert(i<3 && addr[i]==pa && lengths[i]==bytes && flags==(i==2?2u:3u));
    if (stop==opened && reason==1) return false;
    w.map=&maps[i]; w.map->bytes=bytes; w.va=ptr[i]; ++active;
    if (stop==opened && reason==2) --w.map->bytes;
    if (stop==opened && reason==3) w.va=reinterpret_cast<uint32_t *>(reinterpret_cast<uintptr_t>(w.va)+1);
    if (stop==opened && reason==4) awake=false;
    return true;
}
void release(Window &w) {
    if (w.map) { assert(active); --active; }
    w={};
}
int fakeRead(volatile uint32_t *obs,const br_arbiter *arb,int id,uint8_t off,uint8_t *dst) {
    assert(awake && active==3 && obs==bus->obs && arb->core==bus->core && arb->cnfg==bus->cfg && !arb->ee);
    const int rc=bus->read(id,off,dst);
    if (bus->calls==bus->abortAt) awake=false;
    return rc;
}
} // namespace
#define br_read8 fakeRead
#include "NxAdcBridge.inc"
#undef br_read8

static void bridge() {
    Bus b; bus=&b;
    char out[512];
    auto probe=[&](unsigned size=512) {
        opened=0; b.calls=0;
        int n=nx_adc_observe(out,size,[](){return awake;});
        assert(!active && ((n>0 && n==int(strlen(out))) || (n<0 && !*out)));
        return n;
    };
    assert(nx_adc_observe(out,512,nullptr)==-EINVAL);
    assert(nx_bcl_observe(out,512,nullptr)==-EINVAL);
    assert(nx_supply_observe(out,512,nullptr)==-EINVAL);
    assert(nx_shared_rails_observe(out,512,nullptr)==-EINVAL);
    assert(nx_alarm_observe(out,512,nullptr)==-EINVAL);
    // Separate request, shared mapping lifetime. This synthetic bus
    // only has ADC pages and must receive no reads from BCL.
    opened=0; awake=touch=dma=true; nxWcnStackStarted=1;
    assert(nx_shared_rails_observe(out,sizeof out,[](){return awake;})>0);
    assert(strstr(out,"rails=preclaim st=-") && strstr(out," applied=0") && !active && !b.calls);
    opened=0;
    { nx_usb::ObserverGuard held;
      assert(held.ready() && nx_shared_rails_observe(out,sizeof out,[](){return awake;})==-EBUSY);
      assert(!out[0] && !active && !b.calls); }
    opened=0;
    assert(nx_bcl_observe(out,sizeof out,[](){return awake;})>0);
    assert(!strcmp(out,"BCL st=-2 page=701 reg=00 applied=0") && opened==3 && !active && !b.calls);
    opened=0;
    assert(nx_supply_observe(out,sizeof out,[](){return awake;})>0);
    assert(!strcmp(out,"USBSUPPLY st=-2 page=701 reg=00 applied=0") && opened==3 && !active && !b.calls);
    opened=0;
    assert(nx_scpq_before_claim(out,sizeof out,[](){return awake;})>0);
    assert(opened==3 && !active && !b.calls);
    awake=false; opened=0;
    assert(nx_scpq_before_claim(out,sizeof out,[](){return awake;})==-EBUSY && !*out && !opened);
    awake=true;
    opened=0;
    assert(nx_alarm_observe(out,sizeof out,[](){return awake;})>0);
    assert(!strcmp(out,"PMALARM page=10a st=-2 page=70a st=-2 page=70c st=-2 applied=0"));
    assert(opened==3 && !active && !b.calls);
    for (unsigned i=0;i<4;++i) {
        awake=i!=0; touch=i!=1; dma=i!=2; nxWcnStackStarted=i!=3;
        assert(probe()==-EBUSY && !b.calls && !opened);
    }
    awake=touch=dma=true; nxWcnStackStarted=1;
    for (stop=1;stop<=3;++stop) for (reason=1;reason<=4;++reason) {
        awake=true; assert(probe()==(reason==4?-EBUSY:-EIO) && opened==stop && !b.calls);
    }
    stop=0;
    for (b.abortAt=1;b.abortAt<=count;++b.abortAt) {
        awake=true; assert(probe()==-EBUSY && b.calls==b.abortAt);
    }
    awake=true;
    assert(probe(12)==-EOVERFLOW);
    assert(probe()>0 && b.calls==count && !strcmp(out,expected));
    bus=nullptr;
}
static void triggers(unsigned timeout=32) {
    using R=nx_trigger::Rail;
    Bus b; bus=&b; b.trigger();
    awake=true; touch=true; dma=true; nxWcnStackStarted=1;
    stop=0;
    auto sample=[&](int want=0) {
        opened=0; b.calls=0;
        R r{R::Ready,179,0x87,128,2960,2960};
        assert(nx_trigger_rail(&r,[](){return awake;})==want && !active);
        if (want) assert(!r.live() && r.state==R::Missing);
        return r;
    };
    if (timeout!=32) {
        b.fail=timeout; b.code=1;
        assert(sample().state==R::TimedOut && b.calls==timeout+1);
        assert(sample().state==R::Busy && !b.calls);
        bus=nullptr;
        return;
    }
    assert(nx_trigger_rail(nullptr,nullptr)==-EINVAL);
    R r=sample();
    assert(r.live() && r.applied==2960 && b.calls==32 && opened==3);
    assert(nx_trigger_rail(&r,nullptr)==-EINVAL && !r.live());
    { nx_usb::ObserverGuard g;
      assert(g.ready() && sample().state==R::Busy && !b.calls); }
    for (unsigned i=0;i<32;++i) {
        b.fail=i;
        assert(sample().state==R::Denied && b.calls==i+1);
        b.fail=count;
        b.abortAt=i+1;
        assert(!sample(-EBUSY).live() && b.calls==i+1);
        awake=true; b.abortAt=count;
        const auto before=b.values[i];
        b.values[i]=255;
        assert(sample().state==R::Invalid && b.calls==i+1);
        b.values[i]=before^1;
        assert(!sample().live());
        b.values[i]=before;
        for (unsigned j=0;j<2;++j) for (unsigned k=0;k<3;++k) {
            b.page=j; b.mode=k; b.tamper=i;
            assert(sample().state==R::Changed && b.calls==i+1);
            b.core[BR_FEATURES/4]=768;
            b.owner(j)=j; b.trigger();
        }
        b.tamper=count;
    }
    for (unsigned mv=2944;mv<=3024;++mv) {
        for (unsigned k=6;k<10;k+=2) {
            b.values[k]=b.values[31-k]=uint8_t(mv);
            b.values[k+1]=b.values[30-k]=uint8_t(mv>>8);
        }
        r=sample();
        assert(r.requested==mv && r.applied==mv);
        assert(r.live()==(mv>=2960 && mv<=3008 && !(mv%8)));
    }
    b.trigger();
    b.values[8]=b.values[23]=0x98;
    assert(sample().state==R::Mismatch);
    b.trigger();
    constexpr unsigned gates[]={4,5,10,11};
    for (unsigned i:gates) b.values[i]=b.values[31-i]=0;
    assert(sample().state==R::Off);
    b.trigger(); b.values[1]=0x47;
    assert(sample().state==R::Identity && b.calls==2);
    b.trigger(); b.values[3]=174;
    assert(sample().state==R::Identity && b.calls==4);
    b.trigger(); b.map(1)=0;
    assert(sample().state==R::Channel && !b.calls);
    b.trigger(); b.core[BR_APID_MAP/4+7]=0x10100;
    assert(sample().state==R::Channel && !b.calls);
    b.core[0]=0;
    assert(sample().state==R::Layout && !b.calls);
    bus=nullptr;
}
int main(int argc,char **argv) {
    if (argc==2) {
        if (unsigned(atoi(argv[1]))>=36) {triggers(unsigned(atoi(argv[1]))-36);return 0;}
        Bus b;
        b.fail=unsigned(atoi(argv[1])); b.code=1; assert(b.fail<count);
        rejected(b.run(),S::Timeout); assert(b.calls==b.fail+1);
        rejected(b.run(),S::Busy); assert(!b.calls);
        nx_usb::ObserverGuard g; assert(!g.ready());
    } else {
        basic(); faults(); bridge(); triggers();
    }
}
