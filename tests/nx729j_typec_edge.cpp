// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8550B, monitor GET 12. Exercise the real EE0 transaction ordering.
#include "NxUsbSense.h"
#include "NxUsbObserver.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
namespace {
constexpr int rev=23, cc=673, rep=633;
uint32_t core[0x3000/4], cnfg[0x4000/4], obs[0x6000/4];
const br_arbiter arb{core,cnfg,0};
struct Packet {
    uint8_t misc=0xa9, rp=2, first=0x39, last=0x19;
};
struct Model {
    Packet a{}, b{0xa9,2,0x19,0x19};
    unsigned calls=0, failure=0, late=0, sleep=0, turn=0, remap=0;
    int timeout=0;
    bool badEnd=false;
} m;
int transaction(volatile uint32_t *observer,const br_arbiter *a,int apid,uint8_t reg,
                uint8_t *value,uint32_t *failure) {
    nx_usb::ObserverGuard other;
    assert(!other.ready() && observer==obs && a==&arb);
    const auto i=m.calls++;
    assert(i<52);
    if (i<32) {
        const auto &p=i<16?m.a:m.b;
        const uint8_t data[]={0x51,0x47,2,0xae,p.misc,p.rp,(i&8)?p.last:p.first,p.misc};
        const uint8_t addr[]={4,5,4,5,11,6,10,11};
        assert(apid==(i%8<2?rev:cc) && reg==addr[i%8]);
        *value=data[i%8];
        if (i==15 && m.badEnd) *value^=4;
    } else {
        const unsigned j=(i-32)%10;
        constexpr uint8_t addr[]={4,5,8,0x46,0xe8,0xed,0x51,0x54,0x57,11};
        const uint8_t data[]={11,14,128,128,0,0,8,3,5,m.b.misc};
        assert(apid==(j<9?rep:cc) && reg==addr[j]);
        *value=data[j];
    }
    if (m.calls==m.remap) ++cnfg[BR_CNFG_OWNER/4+cc];
    if (m.calls==m.failure) { *failure=9; return m.timeout?1:2; }
    return 0;
}
}
#define br_read8_status transaction
#include "NxTypeC.h"
#undef br_read8_status
#include "NxDisplayUsb.h"
uint32_t nx_usb::ObserverGuard::state=0;

int main() {
    using namespace nx_port_live;
    core[0]=0x70000001;
    core[BR_FEATURES/4]=768;
    core[BR_APID_MAP/4+rev]=0x70100;
    core[BR_APID_MAP/4+cc]=0x72b00;
    core[BR_APID_MAP/4+rep]=0x7fd00;
    auto ready=[](){return !m.sleep || m.calls<m.sleep;};
    auto pin=[](){return int((m.a.misc>>1)&1) ^ int(m.turn && m.calls>=m.turn);};
    auto clock=[]() -> uint64_t {return m.late && m.calls>=m.late?1100:1000;};
    auto take=[&](bool desktop=false){return sampleDisplayMapped(arb,obs,ready,pin,clock,desktop);};
    for (unsigned flip=0;flip<2;++flip) for (unsigned d=0;d<2;++d)
    for (unsigned phase=0;phase<2;++phase) for (unsigned stable=0;stable<2;++stable) {
        m={};
        m.a.misc=m.b.misc=0xa9|(flip<<1);
        if (phase) {m.a.first=0x19;m.a.last=0x39;}
        m.b.first=m.b.last=stable?0x39:0x19;
        const auto s=connectedSample([](uint32_t *g,uint32_t *status) {
            *g=12;*status=0x406b0000;return true;
        },[&](){return withDirection([&](unsigned off){return off?flip:1u;},[&](){return take(d);});},false);
        assert(m.calls==52 && s.state==2 && s.raw.sm==m.b.first && s.raw.sink==2 && s.raw.misc==m.b.misc);
        assert(s.resampled5V && !s.mismatch.field && s.repeater.tuned && !strcmp(s.data,"host"));
        assert(s.contact().matchesAttachment(12,0x406b0000,flip));
        char text[512]{};
        int n=format(text,sizeof text,s,snprintf);
        assert(n>0 && strstr(text," v5_resample=1") && unsigned(n)==strlen(text));
        assert(format(text,n,s,snprintf)<0 && !*text);
    }
    m={}; assert(sampleMapped(arb,obs,ready).state==-7 && m.calls==15);
    m={}; assert(sampleInteractive(arb,obs,ready).state==-7 && m.calls==15);
    for (unsigned v=0;v<256;++v) {
        // Only the two complete sink words can pass a cross-check.
        assert(nx_display_usb::sameSm(0x19,v,true)==(v==0x19||v==0x39));
        assert(nx_display_usb::sameSm(0x19,v,false)==(v==0x19));
        if (v!=0x19 && v!=0x39) {
            m={};m.a.last=v;
            assert(take().state==-7 && m.calls==15);
            m={};m.b.first=m.b.last=v;
            assert(take().state!=2 && m.calls<=52);
        }
    }
    for (uint8_t rp=0;rp<16;++rp) if (rp!=2) {
        m={};m.a.rp=rp;assert(take().state==-7 && m.calls==15);
        m={};m.b.rp=rp;assert(take().state==-7);
    }
    const uint8_t bad[]={0x29,0x2b,0x89,0xb9,0xad,0xa8,0xa1,0x82};
    for (auto misc:bad) {
        m={};m.a.misc=misc;assert(take().state==-7 && m.calls==15);
        m={};m.b.misc=misc;assert(take().state==-7);
    }
    m={};m.b.misc=0xab;assert(take().state==-7 && m.calls==52);
    m={};m.badEnd=true;assert(take().state==-7 && m.calls==16);
    m={};m.b.last=0x39;assert(take(true).state==-7 && m.calls==31);
    for (unsigned i=1;i<=52;++i) {
        m={};m.failure=i;
        const auto s=take();
        assert((s.state!=2 || s.failedApid>=0) && !s.resampled5V && m.calls==i);
        m={};m.sleep=i; assert(take().state!=2 && m.calls==i);
        m={};m.late=i; assert(take().state!=2 && m.calls==i);
        m={};m.turn=i; assert(take().state!=2 && m.calls<=52);
        m={};m.remap=i; assert(take().state!=2 && m.calls<=52);
        cnfg[BR_CNFG_OWNER/4+cc]=0;
    }
    m={};m.timeout=1;m.failure=16;
    assert(take(true).state==-3 && m.calls==16);
    assert(take().state==-8 && m.calls==16);
}
