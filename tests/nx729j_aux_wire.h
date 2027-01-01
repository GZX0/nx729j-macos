// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <assert.h>
#include "NxDpAux.h"
struct AuxWire {
    enum Fault { Ok, Timeout, Lost, Index, Nack, Defer, Repeat, Busy, Truncated, Drop, Refused,
                 Changed, WrongCount, Checksum, InvalidCaps, Fifo, Mask, Side, Cable, DeferredBoth };
    Fault fault=Ok;
    unsigned calls=0, stopAt=0, queued=0, rxPos=0, left=0, irqs=0, status=0, go=0, elapsed=0;
    unsigned n=0, caps=0, reads=0, writes=0, addr=0, clear=0, segment=0, commands=0;
    unsigned attempt=0, serviceReads=0, serviceAt=0;
    bool extended=false;
    uint8_t tx[20]{}, rx[16]{}, image[512]{};
    enum Channel { Clean, NoRecovery, NoAlignment, DropClock, Weak, FailedExit, ChangedPeer, Concurrent, Reserved };
    Channel channel=Clean;
    bool allowLink=false;
    unsigned assigned=4;
    uint8_t rateCode=30, expectedCode=6;
    bool small() const {return assigned==2 && expectedCode==6;}
    void hbr(uint8_t code=10) {
        assert(assigned==2);
        rateCode=code;
        expectedCode=10;
    }
    unsigned linkReads=0, linkWrites=0, cr=0, eq=0, after=0, nackAt=0, changeAt=0;
    uint8_t version=0x14, types=3, interval=0, power=1, mst=0, lanes=4, laneCtrl[9]{}, assr=0;
    void native(unsigned a,bool reading) {
        assert(allowLink);
        if (reading) ++linkReads; else ++linkWrites;
        if (a==0x600 && reading && n==1) {rx[0]=power;return;}
        if (a==0x111 && reading && n==1) {rx[0]=mst;return;}
        if (a==0x100 && reading && n==9) {
            if (channel==Concurrent && linkWrites>=4) laneCtrl[6]=1;
            memcpy(rx,laneCtrl,9);
            return;
        }
        if (a==0x202 && reading && n==6) {
            assert(laneCtrl[0]==expectedCode && (laneCtrl[1]&127)==assigned && laneCtrl[7]==0 && laneCtrl[8]==1);
            if (laneCtrl[2]==0x21) {
                ++cr;
                if (channel==NoRecovery) return;
                if (channel==Weak && cr==1) {rx[assigned==2?4:5]=0x50;return;}
                rx[0]=0x11;
                if (assigned==4) rx[1]=0x11;
            } else {
                if (laneCtrl[2]) {
                    assert(laneCtrl[2]==0x22 || laneCtrl[2]==0x23 || laneCtrl[2]==7);
                    ++eq;
                    if (channel==DropClock) {rx[1]=0x11;return;}
                    if (channel==NoAlignment || (channel==Weak && eq==1)) {
                        rx[0]=rx[1]=0x11;rx[4]=6;return;
                    }
                } else {
                    ++after;
                    if (channel==FailedExit) return;
                }
                rx[0]=0x77;
                if (assigned==4) rx[1]=0x77;
                rx[2]=channel==ChangedPeer ? 0x41 : 1;
            }
            return;
        }
        assert(!reading && ((a==0x100 && n==2) || (a==0x102 && n==1) ||
                           (a==0x103 && n==assigned) || (a==0x107 && n==2)));
        memcpy(laneCtrl+(a-0x100),tx+4,n);
    }
    static void checksum(uint8_t *v) {
        v[127]=0;
        for (unsigned i=0;i<127;++i) v[127]=uint8_t(v[127]-v[i]);
    }
    AuxWire() {
        memset(image+1,255,6);
        image[18]=1;image[19]=4;image[20]=0x82;image[126]=1;
        const uint8_t cta[]={2,3,17,0,0x44,97,95,16,4,0x67,3,12,0,16,0,0,33};
        memcpy(image+128,cta,sizeof cta);
        checksum(image);checksum(image+128);
    }
    bool attached() {
        ++calls;
        return (!stopAt || calls<stopAt) && !(fault==Lost && commands==3);
    }
    void delayUs(unsigned us) {elapsed+=us;}
    void submit(unsigned flags) {
        assert(!go && !status && queued>=4 && clear==3);
        ++commands; clear=0;
        go=flags;
        const unsigned a=(unsigned(tx[0]&15)<<16)|(unsigned(tx[1])<<8)|tx[2];
        const bool reading=(tx[0]&0x10)!=0;
        n=tx[3]+1;
        assert(n<=16 && queued==(reading?4u:4u+n));
        memset(rx,0,sizeof rx);
        if (flags==0x200) {
            if (a==0 || a==0x2200) {
                assert(reading);
                assert(n==15 && (!a || extended));
                ++caps;
                rx[0]=version;rx[1]=rateCode;rx[2]=uint8_t(lanes|128|((types&1)<<6));rx[3]=uint8_t((types&2)<<6);
                rx[13]=assr;rx[14]=interval;
                if (extended && !a) rx[14]=128;
                if (fault==InvalidCaps) rx[2]=0x83;
                if (fault==Changed && caps>=2) rx[1]=20;
            } else if (a==0x201) {
                assert(reading && n==1 && (!linkWrites || (allowLink && after && !laneCtrl[2])));
                rx[0]=uint8_t(++serviceReads==serviceAt?2:0);
            } else native(a,reading);
        } else if (flags==0xb00) {
            assert(!reading && n==1 && (a==0x30 || a==0x50));
            if (a==0x30) {assert(tx[4]==1);segment=1;}
            else {assert(!(tx[4]&15));addr=tx[4];}
            ++writes;
        } else {
            assert(flags==0x300 && reading && n==16 && a==0x50 && writes>reads);
            // Model a sink which resets the segment pointer with STOP.
            memcpy(rx,image+segment*256+addr,16); ++reads; segment=0;
            if (fault==Checksum && reads==1) rx[4]^=1;
            if (fault==Side && reads==17) rx[6]^=4;
        }
        queued=0;
        status=SHENG_DP_INTR_AUX_DONE;
        if (commands==nackAt) status=SHENG_DP_INTR_NACK_DEFER;
        if (commands==changeAt) stopAt=calls+1;
        if (commands==1) switch (fault) {
            case Timeout: status=0;break;
            case Nack: status|=SHENG_DP_INTR_NACK_DEFER;break;
            case WrongCount: status|=SHENG_DP_INTR_WRONG_CNT;break;
            case Refused: status=SHENG_DP_INTR_I2C_DEFER;break;
            default: break;
        }
        if (flags==0x300 && (fault==Repeat || (fault==Defer && reads==2) || fault==DeferredBoth)) {
            status=SHENG_DP_INTR_I2C_DEFER;
            if (fault==DeferredBoth) status|=SHENG_DP_INTR_AUX_DONE;
            addr=0;
        }
    }
    bool load(unsigned pa,unsigned &v) {
        using namespace nx_dp_aux;
        if (!attached()) return false;
        switch (pa) {
            case irq: v=fault==Mask ? SHENG_DP_INTR_AUX_DONE<<2 : status;return true;
            case trans: v=fault==Busy ? 0x200 : go;return true;
            case aux+0xbc: v=0; return true;
            case fifo:
                if (fault==Fifo) return false;
                if (!rxPos++) {v=0;return true;}
                assert(rxPos-2<n);
                v=(unsigned(rx[rxPos-2])<<8)|((rxPos-2)<<16);
                if (fault==Index && rxPos==2) v|=1<<16;
                if (fault==Truncated && rxPos==n+1) return false;
                return true;
            default: assert(false);return false;
        }
    }
    bool store(unsigned pa,unsigned value) {
        using namespace nx_dp_aux;
        if (!attached()) return false;
        switch (pa) {
            case irq: assert(value==(status<<1)); status=0; ++irqs; return true;
            case fifo:
                if (value==0x80000001u) {rxPos=0;return true;}
                assert(queued<sizeof tx && (value&~0xff00u)==(queued?0u:0x80000000u));
                tx[queued++]=uint8_t(value>>8); return true;
            case trans:
                if (value) submit(value);
                else go=0;
                return true;
            case aux+0x4c:
                assert(clear<3 && value==(clear==0?31u:clear==1?159u:0u)); ++clear;
                return fault!=Drop;
            default: assert(false);return false;
        }
    }
};
