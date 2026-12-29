// SPDX-License-Identifier: BSD-2-Clause-Patent
// Simulate the SM8550 AUX FIFO under the actual NX729J link-training code.
#include <assert.h>
#include <string.h>
#include "ShengDp.h"
#include "NxDpMode.h"
struct IOLock {};
struct IOMemoryMap {};
#include "nx_ext0.inc"
constexpr uintptr_t base=0x400000, aux=base+SHENG_DP_AUX_OFF, link=base+SHENG_DP_LINK_OFF;
struct Model {
    ShengDpState st;
    uint8_t tx[20],rx[16];
    int rxIndex;
    unsigned pos,status,operation,fail,detach,intr,shortAt;
    unsigned pattern,phase,eq,drives,crReads,eqReads,disabled,delay,expectedCR,expectedEQ;
    bool stall,loseClock,skip,mainOff,auxOff,atLimit,wrongIndex;
    bool step() {
        assert(st.pending.quiet());
        if (++operation==detach) st.pending.announce();
        return operation!=fail;
    }
    void transfer() {
        assert(pos>=4 && !(tx[0]&15));
        const bool read=tx[0]&16;
        const unsigned addr=unsigned(tx[1])*256+tx[2],len=tx[3]+1;
        assert(len<=16 && pos==4+(read?0:len));
        status=step() ? SHENG_DP_INTR_AUX_DONE : SHENG_DP_INTR_NACK_DEFER;
        if (skip) {status=intr; return;}
        if (status!=SHENG_DP_INTR_AUX_DONE) return;
        memset(rx,0,sizeof rx);
        const unsigned n=st.snap.four_lane?4:2;
        if (addr==0x600) {
            assert(len==1 && st.snap.dpcd.rev>=0x11);
            if (read) rx[0]=0xa2;
            else assert(tx[4]==0xa1);
        } else if(addr==0x100) {
            assert(!read && len==2 && tx[4]==10 && tx[5]==(128+n));
        } else if(addr==0x107) {
            assert(!read && len==2 && tx[4]==0 && tx[5]==1);
        } else if(addr==0x102) {
            assert(!read && len==1);
            if (!tx[4]) {++disabled; phase=0; return;}
            if (tx[4]==0x21) {assert(pattern==1); phase=1;}
            else {assert(pattern==(eq==2?2u:eq==3?4u:8u) && tx[4]==(eq==4?7:0x20+eq)); phase=2;}
        } else if(addr==0x103) {
            assert(!read && len==n && phase);
            for (unsigned i=0;i<len;++i) assert(tx[4+i]==tx[4]);
            ++drives;
        } else {
            assert(addr==0x202 && read && len==6 && phase);
            if (phase==1) {
                assert(delay==expectedCR);
                ++crReads;
                if (atLimit) rx[4]=3;
                else if (!stall && crReads==1) rx[4]=0xc1;
                else if (!stall) rx[0]=rx[1]=0x11;
            } else {
                assert(delay==expectedEQ);
                ++eqReads;
                if (loseClock) return;
                if (eqReads==1) {rx[0]=rx[1]=0x11;rx[4]=0x02;}
                else {rx[0]=rx[1]=0x77;rx[2]=1;}
            }
        }
    }
} h;

void wr32(uintptr_t window,uint32_t offset,uint32_t value) {
    if (window==base) {assert(offset==SHENG_DP_INTR_STATUS);h.status=0;return;}
    if (window==link) {
        assert(h.st.linkClkOn);
        if (offset==SHENG_DP_STATE_CTRL) h.pattern=value;
        else assert(offset==SHENG_DP_MAINLINK_LEVELS);
        return;
    }
    assert(window==aux);
    if (offset==SHENG_DP_AUX_DATA) {
        if (value&1) {h.rxIndex=-1;return;}
        if (value>>31) h.pos=0;
        assert(h.pos<sizeof(h.tx)); h.tx[h.pos++]=uint8_t(value>>8);
    } else {
        assert(offset==SHENG_DP_AUX_TRANS_CTRL);
        if (value&0x200) h.transfer();
    }
}
uint32_t rd32(uintptr_t window,uint32_t offset) {
    if (window==base) {assert(offset==SHENG_DP_INTR_STATUS);return h.status;}
    if (window==link) {
        assert(h.st.linkClkOn);
        if (offset==SHENG_DP_MAINLINK_CTRL) return !h.mainOff;
        assert(offset==SHENG_DP_MAINLINK_LEVELS); return 0;
    }
    assert(window==aux);
    if (offset==SHENG_DP_AUX_CTRL) return !h.auxOff;
    if (offset==SHENG_DP_AUX_TRANS_CTRL) return 0;
    assert(offset==SHENG_DP_AUX_DATA && h.rxIndex<16);
    const int i=h.rxIndex++;
    if (i<0) return 0;
    const unsigned index=h.wrongIndex && unsigned(i)==h.shortAt?99:unsigned(i);
    return (index<<16)|(unsigned(h.rx[i])<<8);
}
bool waitMask(uintptr_t w,uint32_t reg,uint32_t mask,uint32_t value,unsigned,unsigned) {
    assert(w==link && reg==SHENG_DP_MAINLINK_READY && mask==h.pattern*8 && mask==value);
    return h.step();
}
void IODelay(unsigned delay) {h.delay=delay;}
void dpAuxClearPhyIrq(ShengDpState *) {}
void dpAuxReset(ShengDpState *) {}
void phyCalibrateAux(ShengDpState *) {}
void dpQuiesceLinkLocked(ShengDpState *s,bool keep) {assert(keep);s->linkClkOn=s->phyPowered=false;}
void phyPowerOff(ShengDpState *s,bool keep) {assert(keep);s->phyPowered=false;}
bool phyPllEnable(ShengDpState *s,uint32_t,uint8_t,bool) {s->phyPowered=true;return h.step();}
bool dispccEnableLinkClks(ShengDpState *s) {s->linkClkOn=true;return h.step();}
bool phyConfigureLanesPostClk(ShengDpState *,uint32_t,uint8_t,bool) {return h.step();}
void dpCtrlConfigLink(ShengDpState *,uint8_t) {}
void dpCtrlMainlinkEnable(ShengDpState *) {}
void dpCtrlSwReset(ShengDpState *) {}
void dpAuxEnable(ShengDpState *) {}
bool phySetSwingPre(ShengDpState *,uint32_t,uint8_t v,uint8_t p) {assert(v+p<=3);return h.step();}
#include "nx_train.inc"

void init(unsigned eq=4,unsigned rev=0x14,unsigned interval=0,bool four=false) {
    h={};
    auto &st=h.st;
    st.dpMmio.va=base;
    st.auxClkOn=st.phyAuxReady=true;
    auto &s=st.snap;
    s.edid.valid=s.edid.mode_count=s.hpd_state=s.alt_valid=s.dpcd_ok=s.dp_active=1;
    s.alt_count=st.sinkEvent=99;
    s.four_lane=four;
    s.dpcd.rev=rev;
    s.dpcd.max_link_rate_khz=810000;
    s.dpcd.max_lanes=4;
    s.dpcd.enhanced_frame=1;
    s.dpcd.tps3_supported=eq>=3;
    s.dpcd.tps4_supported=eq==4;
    st.dpcdRaw[14]=interval|0x80;
    h.eq=eq;
    h.expectedCR=interval && rev<0x14 ? interval*4000 : 100;
    h.expectedEQ=interval ? interval*4000 : 400;
}
bool run() { return dpTrainAt(&h.st,270000,h.st.snap.four_lane?4:2,false); }
int main() {
    const unsigned revs[]={0x10,0x11,0x13,0x14,0x20};
    for (auto rev:revs) for (unsigned interval=0;interval<5;++interval)
    for (unsigned eq=2;eq<=4;++eq) for (unsigned four=0;four<=1;++four) {
        init(eq,rev,interval,four);
        assert(run());
        const auto &s=h.st.snap;
        assert(s.eq_ok && s.cr_ok && s.trained && s.link_rate_khz==270000 && s.link_lanes==(four?4:2));
        assert(s.train_v==2 && !s.train_p && !h.pattern && h.disabled==1 && h.drives==4 && h.delay==h.expectedEQ);
    }
    init();assert(run());
    const unsigned operations=h.operation;
    assert(operations>=20);
    for (unsigned i=1;i<=operations;++i) for (int unplug=0;unplug<=1;++unplug) {
        init();
        (unplug?h.detach:h.fail)=i;
        assert(!run());
        assert(!h.st.snap.trained && !h.st.snap.eq_ok && !h.pattern && !h.st.linkClkOn && !h.st.phyPowered);
        if (unplug) assert(h.operation==i);
    }
    init(); h.loseClock=true; assert(!run() && !h.st.snap.cr_ok && h.disabled==1);
    init(); h.stall=true; assert(!run() && h.crReads==4 && !h.eqReads && !h.pattern);
    init(); h.atLimit=true; assert(!run() && h.crReads==2 && h.st.snap.train_v==3);
    init(); h.mainOff=true; assert(!run() && !h.drives);
    init(); h.auxOff=true; assert(!run() && !h.drives);
    init(4,0x14,5); assert(!run() && !h.operation);
    init(); ++h.st.snap.alt_count; assert(!run() && !h.operation);
    init(); h.st.snap.hpd_state=0; assert(!run() && !h.operation);
    init(); h.st.systemSleeping=true; assert(!run() && !h.operation);
    init(); h.st.snap.reverse=1; assert(!run() && !h.operation);
    init(); assert(!dpTrainAt(&h.st,270000,4,false) && !h.operation);
    init(); assert(!dpTrainAt(&h.st,269999,2,false) && !h.operation);
    init(); h.st.snap.dpcd.downstream_present=1; assert(!run() && !h.operation);
    // Every interrupt combination, including simultaneous DONE and
    // DEFER, and every possible truncated read in a 16-byte burst.
    uint8_t bytes[16]{};
    for(unsigned flags=0;flags<16;++flags) for(unsigned native=0;native<2;++native) {
        init(); h.skip=true;
        h.intr=(flags&1?SHENG_DP_INTR_AUX_DONE:0)|(flags&2?SHENG_DP_INTR_NACK_DEFER:0)|
               (flags&4?SHENG_DP_INTR_I2C_NACK:0)|(flags&8?SHENG_DP_INTR_I2C_DEFER:0);
        const int rc=dpAuxTransferOnce(&h.st,native,true,0x50,bytes,16,false,false);
        assert(rc==(flags==1 ? 16 : flags==8 && !native ? -2 : !flags ? -3 : -1));
    }
    for (unsigned i=0;i<16;++i) {
        init(); h.skip=h.wrongIndex=true; h.shortAt=i;
        h.intr=SHENG_DP_INTR_AUX_DONE;
        memset(h.rx,0x81,16);
        assert(!dpcdRead(&h.st,0x50,bytes,16) && h.operation==1 && h.st.snap.aux_err==1);
        for (auto b:bytes) assert(!b);
    }
}
