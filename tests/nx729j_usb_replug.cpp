// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxXhciReplug.h"
#include <assert.h>
using namespace nx_usb::xhci;
namespace hot=replug;
struct Model {
    static constexpr unsigned op=0x40,ir=0x820,ext=0x2000,hs=0x440;
    uint32_t reg[aperture/4]{};
    unsigned trace=0,revoke=0,writes=0,us=0,fences=0,bad=0;
    uint32_t &at(unsigned off) { assert(region(off,4) && !(off&3));return reg[off/4];}
    Model() {
        at(0)=0x01100040; at(4)=0x02000110; at(8)=2u<<27;
        at(16)=(ext<<14)|4;at(20)=0x1000;at(24)=0x800;
        at(ext)=0x02000402;at(ext+4)=0x20425355;at(ext+8)=0x101;at(ext+12)=3;
        at(ext+16)=0x03100002;at(ext+20)=0x20425355;at(ext+24)=0x20000102;
        at(ext+28)=7;at(ext+32)=0x00050134;at(ext+36)=0x000a4135;
        at(op+4)=0x19;at(op+8)=1;at(op+0x38)=5;at(op+0x18)=iova(commands)|1;
        at(op+0x30)=iova(dcbaa);at(ir+8)=1;at(ir+16)=iova(erst);at(ir+24)=iova(events+32)|8;
        at(hs)=0x20e03;
    }
    bool resumeLease() { return ++trace!=revoke; }
    bool loadHalted(unsigned off,uint32_t &v) {
        if (!resumeLease()) return false;
        if (writes && at(op)) assert(off==op);
        if (writes && !at(op) && (at(op+4)&0x800) && off!=op) assert(off==op+4);
        v=at(off);return true;
    }
    bool resetHalted(unsigned off) {
        if (!resumeLease()) return false;
        assert(off==op && !at(op) && (at(op+4)&1) && !writes);
        ++writes;at(op)=2;at(op+4)=0x801;return bad!=1;
    }
    void fence() { assert(writes==1);++fences; }
    uint64_t nowMs() const {return bad==2 && writes?0:100+us/1000;}
    void delayUs(unsigned micros) {
        assert(writes && fences==1);
        us+=micros;
        if (us>=1200 && bad!=3) at(op)=bad==4?1:0;
        if (us>=1800 && bad!=5) {
            at(op+4)=bad==6?0:bad==7?5:1;
            at(op+0x38)=at(op+0x18)=at(op+0x30)=at(ir+8)=at(ir+16)=at(ir+24)=0;
            if (bad==8) at(ir+24)=iova(events);
            if (bad==9) at(ext+12)^=1;
            if (bad==10) at(op+0x30)=iova(dcbaa);
            if (bad==11) at(op+0x18)=8;
            if (bad==12) at(ir)=2;
            if (bad==13) at(4)^=1;
            if (bad==14) at(op+0x38)=5;
        }
    }
};
int main() {
    hot::Evidence prior{};
    Model original;
    hot::Result r{};
    hot::ResetHost initial(original,r,Model::op);
    assert(initial.check(prior,true) && !initial.run(prior,true) && !original.writes);
    unsigned checks=0;
    for (unsigned f=0;f<=14;++f) {
        Model b;
        b.bad=f;
        hot::Result t{};
        hot::ResetHost reset(b,t,b.op);
        assert(reset.run(prior,true)==!f);
        assert(b.writes==1 && t.attempts==1 && !reset.run(prior,true));
        if (!f) {
            checks=b.trace;
            assert(checks>100 && t.stage==hot::Complete && b.fences==2 && b.us==1800);
        } else assert(t.stage!=hot::Complete && b.us<=200000);
    }
    for (unsigned i=1;i<=checks;++i) {
        Model b;
        b.revoke=i;
        hot::Result t{};
        hot::ResetHost reset(b,t,b.op);
        assert(!reset.run(prior,true) && b.trace==i && b.writes<=1 && t.stage!=hot::Complete);
    }
    constexpr uint32_t changes[][2]={
        {0,16},{4,1},{8,1u<<27},{16,4},{20,16},{24,32},{Model::ext+12,1},{0x40,1},
        {0x44,1},{0x44,4},{0x44,0x800},{0x48,1},{0x78,4},{0x70,64},{0x74,1},
        {0x58,64},{0x58,8},{0x5c,1},{0x820,2},{0x828,1},{0x830,64},{0x834,1},
        {0x838,16},{0x838,1},{0x83c,1},{0x440,1},{0x440,8},{0x440,16},
        {0x440,0x200},{0x440,1u<<20},{0x440,1u<<23},{0x440,1u<<31},{0x440,1u<<17}
    };
    for (const auto &f:changes) {
        Model b;b.at(f[0])^=f[1];
        hot::Result t{};
        hot::ResetHost reset(b,t,b.op);
        assert(!reset.run(prior,true) && !b.writes && !t.attempts);
    }
    Model b;
    b.at(0x58)=0;b.at(0x440)&=~(1u<<17);
    hot::Evidence id{};
    hot::Result dirty{},clean{},again{};
    assert(!hot::ResetHost(b,dirty,b.op).check(id,true));
    assert(hot::ResetHost(b,clean,b.op).check(id,false));
    assert(hot::ResetHost(b,again,b.op).run(id,false));
}
