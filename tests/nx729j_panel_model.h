// SPDX-License-Identifier: BSD-2-Clause-Patent
// In-memory DSI0 controller shared by the transaction and slider tests.
#pragma once
#include <assert.h>
#include "../package/NxPanelCore.h"

namespace nx_panel_test {
using namespace nx_panel;
struct Model {
    uint32_t r[128]{}, first=0, second=0, gccValue=1;
    uint32_t rawPower=0x80000000, cfgBefore=0x10000, cfgAfter=0x10000;
    uint32_t blank=0, swaps[16]{};
    unsigned ccFault=0, reads=0, gccReads=0, ccReads=0, changes=0, pushes=0;
    unsigned prepared=0, triggered=0, blankDuringSetup=0, blankAfterTrigger=0, blankOnWait=0;
    unsigned cfgReads=0;
    unsigned level=1023, readCount=0, corruptOn=0;
    unsigned frameWaits=0, releaseAt=0;
    bool noDone=false, busyForever=false, badType=false, gateAfterTrigger=false, powerLossAfterTrigger=false;
    Model() {
        swaps[7]=swaps[11]=1;
        r[regVersion/4]=0x20070000; r[regCtrl/4]=0x1f5; r[regTrig/4]=0x104;
        r[regLanes/4]=0x1f0f;
        r[regClock/4]=0x23f; r[regDma/4]=0x10000000; r[regLength/4]=36;
        r[regIrq/4]=0x02000301; // unrelated masks and frame status, stale CMD
    }
    bool displayOn() const { return desktopActive(&blank,swaps); }
    unsigned blankFrames() const { return swaps[8]; }
    void sleepMs(unsigned) { assert(false); } // no delay for a normal reply
    uint32_t gcc() { ++gccReads; return gccValue; }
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
        ++frameWaits;
        if (frameWaits==blankOnWait) blank=1;
        if (frameWaits==releaseAt) {
            r[regStatus/4]=0;
            r[regLanes/4]=0x1f0f;
        }
    }
    void wr(Reg reg, uint32_t v) {
        // A trigger without a completion must not be followed by FIFO reset,
        // retargeting, acknowledgement or another trigger.
        assert(!triggered || (!noDone && !busyForever));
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
            assert(displayOn());
            ++triggered;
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
            if (triggered==blankAfterTrigger) blank=1;
            break;
        case regTpg:
            if (v==tpgFifo && ++prepared==blankDuringSetup) blank=1;
            break;
        case regRxCtrl: case regDma: case regLength: break;
        default: assert(false);
        }
        r[reg/4]=v;
    }
    void restored() const {
        assert(!r[regTpg/4] && !r[regReset/4] && r[regDma/4]==0x10000000 &&
               r[regLength/4]==36 && r[regIrq/4]==0x02000300);
    }
};

// Insert a frame edge at the initial admission sample or at the final
// STATUS/lane check, before the FIFO for a selected packet has been loaded.
struct Admission : Model {
    unsigned after=7, sampleAt=2, samples=0, edgeStatus=0, edgeLanes=0x1f00;
    bool wake=false, edgeRead=false, finalRace=false;
    Reg change=regVersion;
    uint32_t mask=0;
    Admission() { level=2048; }
    uint32_t rd(Reg reg) {
        if (triggered==after && !r[regTpg/4]) {
            if (reg==regVersion && samples==sampleAt) {
                r[change/4]^=mask;
                if (wake) ++swaps[8];
            }
            // sample() reads lanes first. The immediate check reads STATUS first.
            if (reg==regLanes && !edgeRead && (sampleAt==1 ? samples==0 : samples==2)) {
                edgeRead=true;
                return edgeLanes;
            }
            if (reg==regStatus) {
                if (++samples==sampleAt) return edgeStatus;
                if (finalRace && samples==sampleAt+2) return 4;
            }
        }
        return Model::rd(reg);
    }
};
} // namespace nx_panel_test
