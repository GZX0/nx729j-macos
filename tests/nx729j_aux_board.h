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
    Cell regs[256]{};
    unsigned size=0, since=0, writes=0, n=0, stale=0, lost=0, dropped=0;
    bool frozen=false, mismatch=false, cable=true, tx=false, unowned=false;
    unsigned faultTx=0, channelWrites=0, shutdowns=0, lastTx=0, firstTx=0;
    bool patternEnabled=false, running=false;
    bool externalPlane=false,fetching=false;
    unsigned firstFrame=0, videoFault=0, videoSince=0, pushes=0;
    void prepareChart() {
        prepareLink();
        patternEnabled=true;
        word(chart::pixel)=0x80000000;
        word(chart::pixel+4)=1;
        word(chart::pixel+8)=8;
        word(chart::pixel+12)=0xffff;
        word(chart::pixel+16)=0xff00;
        word(chart::p0+0x10)=0x100;
    }
    bool videoWrite(unsigned pa,unsigned v) {
        using namespace nx_dp_aux::chart;
        assert(patternEnabled && allowed(pa) && word(rbr::intf)==1 && word(rbr::cb)==1);
        if (pa==pixel) {
            assert(word(chart::branch)==rbr::off);
            word(pa)=videoFault==1?v:v&~1u;
        } else if (pa==chart::branch) {
            if (v&1) {
                assert(word(pixel+4)==0x2201 && word(pixel+8)==11);
                const unsigned div=wire.small()?240:wire.expectedCode==10?200:120;
                assert(word(pixel+12)==((~(div-11u))&65535u) && word(pixel+16)==((~div)&65535u));
                if (videoFault!=2) word(pa)=1;
            } else {
                assert(!running && !word(p0) && !(word(p0+0x10)&1));
                if (videoFault!=3) word(pa)=rbr::off;
            }
        } else if (pa==irq2) {
            assert(v && (v&~(events<<1))==0 && (word(pa)&(v>>1))==(v>>1));
            word(pa)&=~(v>>1);
        } else {
            if (pa>=pixel && pa<=pixel+16) assert(word(chart::branch)==rbr::off);
            else assert(word(chart::branch)==1);
            word(pa)=v;
        }
        return true;
    }
    void prepareLink() {
        tx=wire.allowLink=true;
        for (unsigned i=0x805c;i<=0x80a0;i+=4) word(cc+i)=0x80000000;
        word(rbr::root)=0x80000000;
        word(rbr::root+4)=1;
        word(rbr::a+0x54)=21;
        word(rbr::b+0x54)=21;
        word(rbr::link+0x38)=228;
    }
    bool channel(unsigned pa,unsigned v) {
        using namespace nx_dp_aux::rbr;
        assert(tx && wire.allowLink && allowed(pa) && !unowned);
        if (!firstTx) firstTx=writes;
        lastTx=writes;
        ++channelWrites;
        if (pa==cb || pa==intf) {
            if (v&1) {
                assert(word(root+4)==0x101 && !(word(root)&1) && word(lanes+0xe4)==3);
                if (pa==intf) assert(word(cb)==1);
                if (faultTx==3 && pa==intf) return true;
                word(pa)=1;
            } else {
                assert(!(word(link)&3));
                if (pa==cb) assert(word(intf)==off);
                if (faultTx==4 && pa==cb) return true;
                word(pa)=off;
            }
        } else if (pa==root || pa==root+4) {
            assert(word(cb)==off && word(intf)==off);
            if (pa==root) word(pa)=faultTx==5 ? v : v&~1u;
            else word(pa)=v;
        } else if (pa==pll+0x118 || pa==lanes+0x10) {
            if (pa==pll+0x118 && v==32) {
                assert(word(lanes+0x10)==9 && word(lanes+0x18)==lanePower() && word(lanes+0x70)==1);
                assert((word(qmp+0x1c)&15)==12 && !word(qmp+0x1c44));
                const bool hbr=wire.expectedCode==10;
                assert(word(pll+0x3c)==(hbr?3u:5u) && word(pll+0x88)==0x34 &&
                       word(pll+0x80)==(hbr?7u:0x37u) && word(pll+0x84)==(hbr?7u:4u) &&
                       word(pll+0x120)==(hbr?8u:4u));
                assert(word(lanes+0x1c)==(word(tlmm+11*4096+4) ? 0x4cu : 0x5cu));
                if (faultTx!=1) {word(pll+0x1f8)=1; word(pll+0x1d0)=3;}
            }
            if (pa==lanes+0x10 && v==0x19 && faultTx!=2) word(lanes+0xe4)=3;
            if (pa==lanes+0x10 && v==0) {
                assert(word(cb)==off && word(intf)==off && word(root+4)==1 && !(word(root)&1));
                assert(!(word(link)&1));
                ++shutdowns;
                word(pll+0x1f8)=word(pll+0x1d0)=word(lanes+0xe4)=0;
            }
            word(pa)=v;
        } else if (pa>=link && pa<link+0x100) {
            assert(word(cb)==1 && word(intf)==1 && word(lanes+0xe4)==3);
            if (pa==link+4 && faultTx!=6) {
                if (v==0x80) {
                    const bool split=wire.assigned==2;
                    const bool rev=word(tlmm+11*4096+4);
                    assert((word(link+8)&0x30)==(split?0x10u:0x30u) && (word(link+0x44)&31)==(split?8u:5u));
                    assert(word(a+0x54)==(split && !rev?0x15u:0x3fu) && word(b+0x54)==(split && rev?0x15u:0x3fu));
                    if (externalPlane) {
                        assert(fetching && !word(chart::p0) && word(chart::p0+0x10)==0x100 &&
                            !word(chart::p0+0x60) && (word(chart::p0+0x14)&16) &&
                            word(chart::p0+0x88)==((word(link)>>8)&1));
                    } else assert(!fetching && word(chart::p0)==1 && word(chart::p0+0x10)==1 &&
                                  word(chart::p0+0x60)==256 && word(chart::p0+0x64)==5);
                    const bool small=wire.small();
                    const bool fifty=wire.image[135]==31;
                    assert(patternEnabled && !running && word(chart::branch)==1 &&
                        word(link+0x1c)==(small?((750u<<16)|1650u):((1125u<<16)|(fifty?2640u:2200u))) &&
                        word(link+0x28)==(small?((720u<<16)|1280u):((1080u<<16)|1920u)) && !wire.laneCtrl[2] && wire.after);
                    assert(word(link+0x10)*(small?24:split?20:12)==word(link+0x18)*11);
                    firstFrame=writes;
                    running=true;
                    videoSince=since;
                    if (videoFault!=4) {word(chart::irq2)|=1; word(link+0x40)=1;}
                } else if (v==0x100) {
                    assert(patternEnabled && running && word(chart::branch)==1);
                    ++pushes;
                    if (videoFault!=5) {running=false;word(chart::irq2)|=8; word(link+0x40)=0;}
                } else word(link+0x40)=v<<3;
            }
            word(pa)=v;
        } else word(pa)=v;
        return true;
    }
    bool remote(unsigned pa) {return pa==trans || pa==irq || pa==fifo || pa==aux+0xbc || pa==aux+0x4c;}
    unsigned &word(unsigned pa) {
        for (unsigned i=0;i<size;++i) if (regs[i].addr==pa) return regs[i].value;
        assert(size<256);
        regs[size].addr=pa;
        return regs[size++].value;
    }
    unsigned lanePower() {
        return wire.assigned==4 ? 0x7d : word(tlmm+11*4096+4)?0x6d:0x75;
    }
    void split() {
        wire.assigned=2;
        wire.rateCode=6;
        if (!(word(qmp+4)&1)) word(qmp)=3;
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
    void delayUs(unsigned us) {
        since+=us;
        if (running && since-videoSince>=17000) {
            videoSince=since;
            if (videoFault!=6) word(chart::irq2)|=64;
            if (videoFault==7) cable=false;
            if (videoFault==8) word(rbr::link+0x40)=0;
        }
    }
    bool fetch(unsigned pa,unsigned &v) {
        assert(owned() && !(pa&3));
        if (remote(pa)) return wire.load(pa,v);
        v=word(pa);
        return true;
    }
    bool put(unsigned pa,unsigned v) {
        assert(owned() && !(pa&3));
        assert((patternEnabled && chart::allowed(pa)) || (tx && rbr::allowed(pa)) || pa==branch || pa==enable || pa==enable+4 || pa==mode || pa==mode+4 ||
               pa==qmp || pa==qmp+4 || pa==qmp+8 || pa==qmp+0x10 || pa==qmp+0x1c ||
               pa==qmp+0x1c40 || pa==qmp+0x20dc || pa==phy+0x18 ||
               (pa>=phy+0x20 && pa<=phy+0x44) || pa==phy+0x54 || pa==aux+0x3c ||
               pa==aux+0x40 || pa==aux+0x30 || remote(pa));
        ++writes;
        if (dropped==writes) return false;
        if (patternEnabled && chart::allowed(pa)) return videoWrite(pa,v);
        if (tx && rbr::allowed(pa)) return channel(pa,v);
        if (remote(pa)) {
            if (pa==trans && v) {
                assert(cable && word(enable)==0x201 && word(enable+4)==0 && word(mode)==0x201);
                assert(word(mode+4)==3*word(tlmm+11*4096+4) && word(branch)==1 &&
                       word(qmp)==(wire.assigned==2?3u:2u) && word(qmp+0x1c)==12 &&
                       (word(phy+0x18)==0x67 || (tx && word(phy+0x18)==lanePower())));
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
