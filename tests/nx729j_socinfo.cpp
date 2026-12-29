// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "NxSocInfo.h"

using nx_soc::Identity;
constexpr unsigned base=0x2000, span=0x4000, toc=nx_soc::toc;
constexpr unsigned slot=toc+32, global=0xfffefffe, header=base+32+16+24;
constexpr unsigned tag=(137u<<16)|0xa5a5;
uint32_t memory[nx_soc::bytes/4];
uint32_t &at(unsigned n) { assert(n<sizeof memory && !(n&3)); return memory[n/4]; }
static unsigned field[6]={0,4,8,0x34,0x38,0x40};
static unsigned payload, peerHeader;
void fixture(bool cached, unsigned line=64, unsigned gap=0) {
    memset(memory,0,sizeof memory);
    at(toc)=0x434f5424; at(toc+4)=1; at(toc+8)=2;
    at(slot)=base; at(slot+4)=span; at(slot+12)=global; at(slot+16)=line;
    at(slot+48)=base+span; at(slot+52)=0x1000; at(slot+60)=0x20000;
    at(base)=0x54525024; at(base+4)=global; at(base+8)=span;
    at(base+32)=0x0042a5a5; at(base+36)=24; at(base+40)=1;
    at(base+12)=header-base; at(base+16)=span;
    const unsigned stride=line>16 ? line : 16;
    unsigned h=header;
    peerHeader=0;
    if (cached) {
        const unsigned peer=base+span-stride;
        peerHeader=peer;
        at(peer)=0x0090a5a5; at(peer+4)=128; at(peer+8)=(stride-16)<<16;
        h=peer-128-stride;
        payload=h-256;
        at(base+16)=payload-base-gap;
    } else {
        payload=h+16+8;
        at(base+12)=payload-base+256;
    }
    at(h)=tag; at(h+4)=256; at(h+8)=((cached ? stride-16 : 8)<<16)|12;
    for (unsigned i=0;i<256;i+=4) at(payload+i)=0xdeadbeef;
    at(payload)=19; at(payload+4)=519; at(payload+8)=0x20000;
    at(payload+0x34)=8; at(payload+0x38)=0x10000; at(payload+0x40)=0;
}

struct Trace {
    unsigned count=0, fields=0, fail=0, disturb=0, offset=0;
    bool strict=true;
};
bool inspect(Trace &t, Identity &id) {
    return nx_soc::observe([&](unsigned n, uint32_t &v) {
        if (++t.count==t.fail) return false;
        assert(t.count<30000 && !(n&3) && n<sizeof memory);
        if (t.strict) {
            if (n>=payload && n<payload+256) {
                assert(t.fields<12 && n==payload+field[t.fields<6?t.fields:11-t.fields]);
                ++t.fields;
            } else {
                assert(n<base+48 || n>=header);
                assert(n<base+span || n>=toc);
                if (peerHeader) assert(n<peerHeader-128 || n>=peerHeader);
            }
        }
        v=at(n);
        if (t.disturb && t.count>=t.disturb && n==t.offset) v^=1;
        return true;
    },id);
}
void reject(unsigned pos, uint32_t word) {
    const unsigned saved=at(pos);
    at(pos)=word;
    Trace t{};
    t.strict=false;
    Identity id{19,519,0x20000,8,0x10000,0};
    assert(!inspect(t,id) && id.same({}));
    at(pos)=saved;
}
void transitions() {
    Identity id{};
    Trace good{};
    assert(inspect(good,id) && id.mtp() && good.fields==12);
    for (unsigned i=1;i<=good.count;++i) {
        Trace t{};
        t.fail=i;
        assert(!inspect(t,id) && t.count==i && id.same({}));
    }
    for (unsigned pos:field) {
        Trace t{};
        t.disturb=good.count/2; t.offset=payload+pos;
        assert(!inspect(t,id) && !id.mtp());
    }
    constexpr unsigned directory[]={slot+16,base+8,base+12,base+16,toc+8};
    for (unsigned pos:directory) {
        Trace t{};
        t.offset=pos;
        // Force changes at the start of the third walk.
        t.disturb=2*good.count/3+1;
        assert(!inspect(t,id) && id.same({}));
    }
}
int main() {
    constexpr unsigned lines[]={0,8,16,32,64,128,256}, chips[]={519,536};
    for (unsigned line:lines) {
        fixture(false,line);
        transitions();
        fixture(true,line);
        transitions();
        fixture(true,line,line>16?line:16);
        transitions();
    }
    fixture(false);
    Identity id{};
    for (unsigned fmt=6;fmt<=19;++fmt) {
        at(payload)=fmt;
        for (unsigned soc:chips) {
            at(payload+4)=soc;
            for (unsigned rev=1;rev<=2;++rev) {
                at(payload+8)=rev<<16;
                Trace t{};
                assert(inspect(t,id) && id.mtp());
            }
        }
    }
    for (unsigned off:field) {
        if (!off) continue;
        unsigned saved=at(payload+off);
        at(payload+off)^=1;
        Trace t{};
        assert(inspect(t,id) && !id.mtp());
        at(payload+off)=saved;
    }
    reject(payload,0); reject(payload,5); reject(payload,20); reject(payload,0x10006);
    reject(toc,0); reject(toc+4,2); reject(toc+8,0); reject(toc+8,85);
    reject(slot,0); reject(slot,base+1); reject(slot,0xfffffff8);
    reject(slot+4,112); reject(slot+4,0xfffffff8); reject(slot+12,0xffff0000);
    reject(slot+16,7); reject(slot+16,0x80000000); reject(slot+60,global);
    reject(slot+48,base+span-8); reject(slot+48,base-0x800);
    reject(base,0); reject(base+4,0); reject(base+8,span+8);
    reject(base+12,30); reject(base+12,span+8); reject(base+16,span+8); reject(base+16,32);
    reject(base+32,tag); reject(base+36,0); reject(base+36,0xfffffff8);
    reject(header,tag^1); reject(header,tag^(1u<<16)); reject(header+4,0xfffffff8);
    reject(header+8,(8u<<16)|256); reject(header+8,(8u<<16)|189);
    reject(header+8,0xffff0000); reject(header+8,0x00040000);
    fixture(true);
    const unsigned h=payload+256;
    reject(h,0); reject(h+4,0xfffffff8); reject(h+8,0x00400000);
    reject(base+16,payload-base+8); reject(base+16,payload-base-8);
    reject(base+span-64,tag); reject(base+span-64+4,0);
    // Two valid listings of item 137, one on each side, are ambiguous.
    at(header)=tag; at(header+4)=128; at(header+8)=0;
    reject(base+12,header-base+16+128);
    return 0;
}
