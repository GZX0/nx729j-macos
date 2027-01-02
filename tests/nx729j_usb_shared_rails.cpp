// SPDX-License-Identifier: BSD-2-Clause-Patent
// In-memory arbiter only. TYPE:SUBTYPE and initial VSET follow the Wire
// fixture. APIDs, full status, VSET_VALID and all faults are synthetic.
#include "NxUsbSharedRails.h"
#include <assert.h>
#include <string.h>

using S = nx_usb::SharedRails;
namespace {
constexpr unsigned pages[]={0x6aa,0x1cf};
constexpr unsigned sequence[]={0,1,1,0};
constexpr uint8_t registers[]={4,5,8,0x46,0x40,0x41,0x42,0x43,8,0x46,4,5};
struct Fixture {
    uint32_t core[0x3000/4]{}, cnfg[0x4000/4]{};
    br_arbiter arb{core,cnfg,0};
    uint8_t regs[2][0x47]{};
    int ids[2]={767,0};
    unsigned calls=0, fault=48, remap=0;
    uint8_t flip=0;
    int error=0;
    uint32_t &map(int id) { return core[BR_APID_MAP/4+id]; }
    void levels(unsigned index, unsigned req, unsigned valid) {
        auto *r=regs[index];
        r[0x40]=uint8_t(req); r[0x41]=uint8_t(req>>8);
        r[0x42]=uint8_t(valid); r[0x43]=uint8_t(valid>>8);
    }
    Fixture() {
        core[0]=0x70000001;
        core[1]=768;
        for (unsigned i=0;i<2;++i) {
            map(ids[i])=0x1000000 | (pages[i]<<8);
            cnfg[ids[i]]=2;
            regs[i][4]=i ? 4 : 0x1c;
            regs[i][5]=i ? 0xae : 0x11;
            regs[i][8]=0x87;
            regs[i][0x46]=0x80;
        }
        map(768)=map(767); // Ignore out-of-range APIDs.
        levels(0,1856,1856);
        levels(1,1800,1800);
    }
    S run() {
        return nx_usb::readSharedRails(arb,[&](int id,uint8_t reg,uint8_t *dst) {
            const unsigned n=calls++;
            assert(n<48 && reg==registers[n%12] && dst);
            const unsigned i=sequence[n/12];
            assert(id==ids[i] && ((map(id)>>8)&0xfff)==pages[i]);
            *dst=regs[i][reg];
            if (n!=fault) return 0;
            *dst^=flip;
            if (remap==1) map(id)^=1u<<24;
            if (remap==2) cnfg[id]^=2;
            if (remap==3) ++core[1];
            if (remap==4) map(ids[1-i])^=1u<<8;
            if (remap==5) { map(42)=map(id); cnfg[42]=3; }
            return error;
        });
    }
    void reject(int state,unsigned page,unsigned n,const char *why=nullptr,unsigned previous=0) {
        const auto s=run();
        assert(s.state==state && s.page==page && calls==n && !s.l15b.mv && !s.s6g.mv);
        assert((s.change!=nullptr)==(why!=nullptr));
        assert((!why || !strcmp(s.change,why)) && s.previousStatus==previous);
        if (state!=S::Range && state!=S::Mismatch)
            assert(!s.l15b.requested && !s.l15b.applied && !s.s6g.requested && !s.s6g.applied);
    }
};

void routing() {
    Fixture f, baseline;
    const auto s=f.run();
    assert(s.state==S::Stable && !s.page && f.calls==48 && !s.change && !s.previousStatus);
    assert(s.l15b.kind==0x04ae && s.s6g.kind==0x1c11);
    assert(s.l15b.status==0x87 && s.s6g.status==0x87 && s.l15b.enable==0x80 && s.s6g.enable==0x80);
    assert(s.l15b.mv==1800 && s.s6g.mv==1856);
    assert(!memcmp(f.core,baseline.core,sizeof f.core) && !memcmp(f.cnfg,baseline.cnfg,sizeof f.cnfg));
    assert(!memcmp(f.regs,baseline.regs,sizeof f.regs));
    for (unsigned i=0;i<5;++i) {
        Fixture a;
        if (i==0) a.arb.core=nullptr;
        if (i==1) a.arb.cnfg=nullptr;
        if (i==2) ++a.arb.ee;
        if (i==3) --a.core[0];
        if (i==4) ++a.core[1];
        a.reject(S::Layout,0,0);
    }
    for (unsigned i=0;i<2;++i) {
        Fixture missing, invalid, duplicate, local;
        missing.map(missing.ids[i])=0;
        missing.reject(S::Channel,pages[i],0);
        invalid.cnfg[invalid.ids[i]]=UINT32_MAX;
        invalid.reject(S::Channel,pages[i],0);
        duplicate.map(99)=duplicate.map(duplicate.ids[i]);
        duplicate.cnfg[99]=1;
        duplicate.reject(S::Channel,pages[i],0);
        duplicate.cnfg[99]=duplicate.cnfg[duplicate.ids[i]]=0;
        duplicate.reject(S::Channel,pages[i],0);
        local.map(99)=local.map(local.ids[i]);
        local.ids[i]=99; // Prefer the single EE0 route.
        assert(local.run().state==S::Stable);
    }
}

void integrity() {
    for (unsigned n=0;n<48;++n) {
        const unsigned i=sequence[n/12], page=pages[i];
        for (int err=1;err<=2;++err) {
            Fixture a;
            a.fault=n;
            a.error=err;
            a.reject(err==1 ? S::TimedOut : S::ReadError,page,n+1);
        }
        for (unsigned mode=1;mode<=4;++mode) {
            Fixture a;
            a.fault=n;
            a.remap=mode;
            a.reject(S::Unstable,mode==4 ? pages[1-i] : page,n+1,mode==3?"layout":"route");
        }
        Fixture b;
        b.fault=n; b.flip=1;
        const unsigned r=registers[n%12];
        if (r==4 || r==5) b.reject(S::Type,page,n+1+unsigned(r==4));
        else if (r==0x46) b.reject(S::NotReady,page,n+1);
        else if (r==8) {
            const bool first=n<24 && n%12==2;
            b.reject(S::Unstable,page,first ? n+7 : n+1,"status",first?0x86:0x87);
            Fixture low;
            low.fault=n; low.flip=8;
            low.reject(S::Unstable,page,first ? n+7 : n+1,"status",first?0x8f:0x87);
        }
        else b.reject(S::Unstable,page,i ? 36 : 48,r<0x42 ? "vset" : "valid");
    }
    Fixture changed;
    changed.fault=47; changed.remap=5;
    changed.reject(S::Unstable,pages[0],48,"route");
    for (unsigned i=0;i<2;++i) {
        Fixture f;
        const auto s=nx_usb::readSharedRails(f.arb,[&](int id,uint8_t reg,uint8_t *dst) {
            const unsigned rail=sequence[f.calls++/12];
            assert(id==f.ids[rail]);
            *dst=f.regs[rail][reg];
            if (i==rail && f.calls>24 && (reg==0x40 || reg==0x42)) *dst^=8;
            return 0;
        });
        assert(s.state==S::Unstable && s.page==pages[i] && s.change && !strcmp(s.change,"both"));
        assert(!s.l15b.requested && !s.s6g.requested && !s.l15b.applied && !s.s6g.applied);
        assert(f.calls==(i?36u:48u));
    }
}

void limits() {
    for (unsigned i=0;i<2;++i) {
        const unsigned first=i*12;
        const uint8_t badStatus[]={0,0x7f,0xa0,0xc0,0xff};
        for (auto value:badStatus) {
            Fixture f;
            f.regs[i][8]=value;
            f.reject(S::NotReady,pages[i],first+3);
        }
        Fixture off;
        off.regs[i][0x46]=0;
        off.reject(S::NotReady,pages[i],first+4);
        Fixture mismatch;
        mismatch.levels(i,1800,1808);
        const auto s=mismatch.run();
        const auto &rail=i ? s.l15b : s.s6g;
        assert(s.state==S::Mismatch && s.page==pages[i] && !s.l15b.mv && !s.s6g.mv);
        assert(rail.requested==1800 && rail.applied==1808);
        const unsigned levels[]={0,1792,1800,1801,1808,1856,1860,1896,1900,1904,2000,2008,65535};
        for (auto v:levels) {
            Fixture f;
            f.levels(i,v,v);
            const bool ok=i ? v==1800 : (v>=1800 && v<=2000 && !(v%8));
            if (!ok) f.reject(S::Range,pages[i],48);
            else {
                const auto result=f.run();
                assert(result.state==S::Stable && (i ? result.l15b : result.s6g).mv==v);
            }
        }
    }
}
} // namespace
int main() { routing(); integrity(); limits(); }
