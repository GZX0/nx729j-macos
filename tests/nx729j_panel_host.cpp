// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Wall -Wextra -Werror tests/nx729j_panel_host.cpp
#include <assert.h>
#include "../package/NxPanelCore.h"
using namespace nx_panel;

struct Model {
    uint32_t r[128]{}, first=0, second=0, gccValue=1;
    uint32_t rawPower=0x80000000, cfgBefore=0x10000, cfgAfter=0x10000;
    unsigned ccFault=0, reads=0, ccReads=0, changes=0, pushes=0;
    unsigned cfgReads=0;
    unsigned level=1023, readCount=0, corruptOn=0;
    unsigned frameWaits=0, releaseAt=0;
    bool noDone=false, busyForever=false, badType=false, gateAfterTrigger=false, powerLossAfterTrigger=false;
    Model() {
        r[regVersion/4]=0x20070000; r[regCtrl/4]=0x1f5; r[regTrig/4]=0x104;
        r[regLanes/4]=0x1f0f;
        r[regClock/4]=0x23f; r[regDma/4]=0x10000000; r[regLength/4]=36;
        r[regIrq/4]=0x02000301; // unrelated masks and frame status, stale CMD
    }
    uint32_t gcc() const { return gccValue; }
    uint32_t cc(unsigned off) {
        ++ccReads;
        if (off==0x9000) return rawPower;
        if (off==0x9004) return (++cfgReads & 1u) ? cfgBefore : cfgAfter;
        if (off==ccFault) return 0;
        return 1;
    }
    uint32_t rd(Reg reg) { ++reads; return r[reg/4]; }
    void wait(unsigned us) {
        if (us!=50) return;
        assert(!changes);
        if (++frameWaits==releaseAt) {
            r[regStatus/4]=0;
            r[regLanes/4]=0x1f0f;
        }
    }
    void wr(Reg reg, uint32_t v) {
        ++changes;
        switch (reg) {
        case regIrq:
            assert((v&~(done|bta))==0x02000200);
            r[reg/4]&=~(v&(done|bta));
            return;
        case regReset:
            if (v) pushes=0;
            break;
        case regPush:
            assert(r[regTpg/4]==tpgFifo && pushes<2);
            (pushes++ ? second:first)=v;
            return;
        case regGo:
            assert(v==1 && r[regTpg/4]==0x30006 && pushes==2 && r[regDma/4]==0x14000000);
            if (first==0xc0390003) {
                assert(r[regLength/4]==8 && (second&0xff0000ff)==0xff000051);
                level=(second&0xff00)|((second>>16)&255);
                assert(level>=64 && level<=3515);
            } else {
                assert(r[regLength/4]==4 && !second);
                if (first==0xa0060052) {
                    ++readCount;
                    r[regRxCtrl/4]=4u<<16;
                    r[regRx/4]=(badType?0x21000000u:0x22000000u) |
                            ((level+(corruptOn==readCount))<<8) | 0x53;
                    r[regIrq/4]|=bta;
                } else assert(first==0x80370002 || first==0x801500fe);
            }
            if (!noDone) r[regIrq/4]|=done;
            if (busyForever) r[regStatus/4]=2;
            if (gateAfterTrigger) gccValue=0;
            if (powerLossAfterTrigger) cfgBefore=0x8000;
            break;
        case regRxCtrl: case regTpg: case regDma: case regLength: break;
        default: assert(false);
        }
        r[reg/4]=v;
    }
    void restored() const {
        assert(!r[regTpg/4] && !r[regReset/4] && r[regDma/4]==0x10000000 &&
               r[regLength/4]==36 && r[regIrq/4]==0x02000300);
    }
};

int main() {
    static_assert(dbvWord(1023)==0xffff0351 && dbvWord(1024)==0xff000451);
    Model m;
    Session s;
    Sample snap;
    assert(sample(m,snap) && !m.changes && snap.gate==Gate::Ready);
    assert(s.step(m,2)==EINVAL && !m.changes);
    assert(s.step(m,1)==EAGAIN && s.step(m,-1)==EAGAIN && !m.changes);
    assert(!s.step(m,0) && s.base==1023 && s.current==1023 && s.writes==0);
    for (int i=0;i<4;++i) assert(!s.step(m,-1));
    assert(s.step(m,-1)==ERANGE && m.level==895 && s.writes==4);
    assert(!s.step(m,0) && m.level==1023);
    assert(!s.step(m,1) && m.level==1055);
    assert(!s.step(m,0) && m.level==1023);
    m.restored();
    // Raw bit 31 is not the MDSS power acknowledgement. Both CFG samples
    // must report UP complete, even if the raw register still says ON.
    Model cfgOnly;
    cfgOnly.rawPower=0x802;
    cfgOnly.cfgBefore=0x10007; cfgOnly.cfgAfter=0x10008;
    assert(sample(cfgOnly,snap) && snap.gate==Gate::Ready && cfgOnly.cfgReads==2);
    assert(snap.power==0x802 && snap.cfg==0x10007 && snap.cfg2==0x10008 && !cfgOnly.changes);
    Model invalidRaw; invalidRaw.rawPower=UINT32_MAX;
    assert(!sample(invalidRaw,snap) && snap.gate==Gate::Power && snap.power==UINT32_MAX);
    assert(!invalidRaw.cfgReads && !invalidRaw.reads && !invalidRaw.changes);
    const uint32_t powerFaults[]={0,0x8000,0x18000,0x80000000,UINT32_MAX};
    for (auto value:powerFaults) {
        for (unsigned after=0;after<2;++after) {
            Model f; Session p;
            f.gccValue=0x80000003;
            (after ? f.cfgAfter : f.cfgBefore)=value;
            Sample state;
            assert(!sample(f,state) && state.gate==Gate::Power && state.power==0x80000000);
            assert((after ? state.cfg2 : state.cfg)==value && f.ccReads==(after ? 9u : 2u));
            f.cfgReads=0;
            assert(p.step(f,0)==ENOTSUP && !f.reads && !f.changes && !p.packets);
        }
    }
    Model lostPower; Session inFlight;
    lostPower.powerLossAfterTrigger=true;
    assert(inFlight.step(lostPower,0)==EIO && inFlight.stopped && inFlight.packets==1 && !inFlight.writes);
    assert(lostPower.r[regTpg/4]==tpgFifo); // no reset after power loss
    const unsigned gates[]={0x80a4,0x800c,0x8004,0x8028,0x802c,0x8038};
    for (auto g:gates) {
        Model f; Session p;
        f.ccFault=g;
        assert(p.step(f,0)==ENOTSUP && !f.reads && !f.changes);
    }
    const uint32_t disabled[]={0,2,0x80000000,0x80000001,0x80000002,UINT32_MAX};
    for (auto value:disabled) {
        Model off; off.gccValue=value;
        assert(!sample(off,snap) && snap.gate==Gate::Gcc && !off.ccReads && !off.reads && !off.changes);
    }
    const uint32_t enabled[]={3,0x80000003,0x88000003};
    for (auto value:enabled) {
        Model hw; hw.gccValue=value;
        assert(sample(hw,snap) && snap.gate==Gate::Ready && hw.ccReads && hw.reads && !hw.changes);
        for (auto g:gates) {
            Model f; Session p;
            f.gccValue=value; f.ccFault=g;
            assert(p.step(f,0)==ENOTSUP && !f.reads && !f.changes);
        }
        Session lost; hw.gateAfterTrigger=true;
        assert(lost.step(hw,0)==EIO && lost.stopped && !lost.writes);
    }
    // Other DISPCC branches do not share the GCC hardware gating rule.
    assert(!running(0x80000003));
    Model frame; Session bounded;
    frame.gccValue=0x80000003;
    frame.r[regStatus/4]=4; frame.r[regLanes/4]=0x1f00;
    assert(bounded.step(frame,0)==EBUSY && frame.frameWaits==340 && !frame.changes && !bounded.stopped);
    frame.releaseAt=345;
    assert(!bounded.step(frame,0) && frame.frameWaits==345 && bounded.base==1023 && !bounded.writes);
    const uint32_t notFrame[]={1,2,5,0x10,0x80000004};
    for (auto busy:notFrame) {
        Model f;
        f.r[regStatus/4]=busy;
        assert(!acquireIdle(f,snap) && !f.frameWaits && !f.changes);
    }
    Model ulps;
    ulps.r[regStatus/4]=4; ulps.r[regLanes/4]=0xf00;
    assert(!acquireIdle(ulps,snap) && !ulps.frameWaits && !ulps.changes);
    struct Fault { Reg reg; uint32_t value; };
    const Fault bad[]={{regVersion,0},{regCtrl,0x1f7},{regTrig,0},{regDma,0x80000000},
        {regTpg,1},{regIrq,2},{regIrq,error},{regStatus,4},{regFifo,0x400},{regPhy,1},
        {regPll,0x10000},{regClock,0},{regTimeout,1},{regAck,1},{regRxCtrl,1},{regReset,1},
        {regLanes,0x11f0f},{regLanes,0x1f0e},{regFifo,0x4000},{regStatus,0x80000000},{regCtrl,0xf5}};
    for (auto fault:bad) {
        Model f; Session p;
        f.r[fault.reg/4]=fault.value;
        assert(p.step(f,0)!=0 && !f.changes);
    }
    for (unsigned kind=0;kind<7;++kind) {
        Model f; Session p;
        f.noDone=kind==0; f.busyForever=kind==1; f.badType=kind==2;
        f.corruptOn=kind==3 ? 2 : kind==4 ? 4 : 0;
        f.gateAfterTrigger=kind==5;
        if (kind==6) f.level=3516;
        if (kind==4) assert(!p.step(f,0));
        assert(p.step(f,kind==4 ? 1:0)!=0 && p.stopped && p.writes==(kind==4 ? 1u:0u));
        unsigned before=f.changes;
        assert(p.step(f,0)==EIO && f.changes==before);
        if (kind!=1 && kind!=5) f.restored();
    }
    Model bright; Session cap; bright.level=2047;
    assert(!cap.step(bright,0));
    assert(cap.step(bright,1)==ERANGE && !cap.writes);
    Model dim; Session floor; dim.level=64;
    assert(!floor.step(dim,0));
    assert(floor.step(dim,-1)==ERANGE && !floor.writes);
    Model drift; Session owned;
    assert(!owned.step(drift,0)); ++drift.level;
    assert(owned.step(drift,1)==EIO && !owned.writes && owned.stopped);
}
