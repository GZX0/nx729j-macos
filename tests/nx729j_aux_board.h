// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "nx729j_aux_wire.h"
#include "NxDpProbe.h"
namespace model {
using namespace nx_dp_aux;
constexpr unsigned branch=nx_dp_aux::clock;
struct Board {
    AuxWire wire{};
    struct Cell {unsigned addr,value;};
    Cell regs[112]{};
    unsigned size=0, since=0, writes=0, n=0, stale=0, lost=0, dropped=0;
    bool frozen=false, mismatch=false, cable=true;
    bool remote(unsigned pa) {return pa==trans || pa==irq || pa==fifo || pa==aux+0xbc || pa==aux+0x4c;}
    unsigned &word(unsigned pa) {
        for (unsigned i=0;i<size;++i) if (regs[i].addr==pa) return regs[i].value;
        assert(size<112);
        regs[size].addr=pa;
        return regs[size++].value;
    }
    Board(bool reverse=false,bool cold=false,bool input=true,bool gated=true) {
        word(cc+0x9000)=0x80000000;word(cc+0x80a4)=1;
        word(0x139008)=word(0x15001c)=0x10000;
        word(0x1fd5108)=word(0x1fd5118)=word(0x139060)=word(0x139064)=1;
        word(0x139068)=0x80000000;
        word(0x139000)=1;
        for (unsigned i=0x8040;i<=0x8054;i+=4) word(cc+i)=0x80000000;
        word(branch)=gated?0x80000000:1;
        word(tlmm+11*4096)=1;word(tlmm+11*4096+4)=reverse;
        word(enable)=word(mode)=input?1:0x201;
        word(enable+4)=input?1:3;
        word(mode+4)=input?2:0;
        word(qmp+4)=cold?1:0;
        word(qmp+0x1c00)=1;
        word(qmp+0x1c)=cold?15:12;
        word(qmp+8)=cold?0:1;
        word(qmp+0x10)=cold?0:reverse?3:2;
        word(qmp)=cold?0:2;
        word(dp)=0x10020000;
        word(phy+0x18)=2;
    }
    bool owned() {return !lost || writes<lost;}
    bool current() {++n;return owned() && cable && (!stale || n<stale);}
    void delayUs(unsigned us) {since+=us;}
    bool fetch(unsigned pa,unsigned &v) {
        assert(owned() && !(pa&3));
        if (remote(pa)) return wire.load(pa,v);
        v=word(pa);
        return true;
    }
    bool put(unsigned pa,unsigned v) {
        assert(owned() && !(pa&3));
        assert(pa==branch || pa==enable || pa==enable+4 || pa==mode || pa==mode+4 ||
               pa==qmp || pa==qmp+4 || pa==qmp+8 || pa==qmp+0x10 || pa==qmp+0x1c ||
               pa==qmp+0x1c40 || pa==qmp+0x20dc || pa==phy+0x18 ||
               (pa>=phy+0x20 && pa<=phy+0x44) || pa==phy+0x54 || pa==aux+0x3c ||
               pa==aux+0x40 || pa==aux+0x30 || remote(pa));
        ++writes;
        if (dropped==writes) return false;
        if (remote(pa)) {
            if (pa==trans && v) {
                assert(cable && word(enable)==0x201 && word(enable+4)==0 && word(mode)==0x201);
                assert(word(mode+4)==3*word(tlmm+11*4096+4) && word(branch)==1 &&
                       word(qmp)==2 && word(qmp+0x1c)==12 && word(phy+0x18)==0x67);
            }
            return wire.store(pa,v);
        }
        if (pa==branch) {
            if (!frozen) word(pa)=v&1 ? 1 : 0x80000000;
            return true;
        }
        if (pa==enable || pa==mode || pa==enable+4 || pa==mode+4) {
            if (pa==mode || pa==mode+4) assert(word(enable+4)&1);
            const unsigned pin=pa&~7u;
            if (pa==pin) word(pa)=v;
            const unsigned latch=pa==pin ? word(pin+4)&2 : v&2;
            const unsigned input=word(pin)==1 ? (pin==enable) : (latch>>1);
            word(pin+4)=latch|input;
            if (mismatch && pa==enable+4 && !latch) word(pin+4)=1;
            return true;
        }
        word(pa)=v;
        return true;
    }
    bool equals(Board &prior) {
        // The preloaded output latches are also part of the contract.
        for (unsigned i=0;i<size;++i) if (regs[i].value!=prior.word(regs[i].addr)) return false;
        return true;
    }
};
inline nx_dp_switch::Target target(bool reverse) {
    return {reverse?nx_dp_switch::Path::Reverse:nx_dp_switch::Path::Normal,"hpd",10,13,4,true,false};
}
} // namespace model
