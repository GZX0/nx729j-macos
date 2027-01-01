// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <string.h>
#include "nx729j_aux_board.h"
#include "NxDpuScan.h"
namespace model {
using namespace nx_dpu;
// COFF limits static alignment to 8192.
static uint32_t backing[(8*1024*1024+16384)/4];
static uint32_t *const pixels=backing+((0-uintptr_t(backing))&16383)/4;
struct Screen : Board {
    Cell dregs[192]{};
    unsigned ds=0,mem=0,cleaned=0,mapped=0,release=0,maps=0,unmaps=0;
    unsigned provider=0x80000003,fault=0,droppedAt=0,cutAt=0,uncertainAt=0,stores=0;
    unsigned frameUs=0;
    bool power=true,desktop=false,stuckSwap=false;
    unsigned swaps=0;
    unsigned &reg(unsigned off) {
        assert(readable(off));
        for (unsigned j=0;j<ds;++j) if (dregs[j].addr==off) return dregs[j].value;
        assert(ds<192);
        dregs[ds].addr=off;
        return dregs[ds++].value;
    }
    Screen(bool reverse=false,bool cold=true,bool two=false) : Board(reverse,cold) {
        prepareChart();
        externalPlane=true;
        if (two) split();
        word(chart::p0+0x10)=0;
        reg(mdp)=0x90000000;
        reg(0x16000+0xf4)=2;
        reg(intf+0x25c)=0xf000f;
        reg(intf+0xac)=97;
        reg(dma+0x14)=0x14000000;
        reg(pp+0xe0)=1;
    }
    bool dpuOwned() {return owned() && power && (!cutAt || stores<cutAt);}
    unsigned dpuProvider() {return provider;}
    bool dpuRead(unsigned off,unsigned &v) {
        assert(dpuOwned() && readable(off));
        v=reg(off);
        return true;
    }
    bool dpuWrite(unsigned off,unsigned v) {
        assert(dpuOwned() && writable(off) && mapped && word(chart::branch)==1);
        assert(off!=dma+0x70 && off!=dma+0x44 && off!=mdp+0x14);
        assert((off>=0x17000 && off<0x18000) || (off>=0x2d000 && off<0x2d400) ||
               (off>=0x49000 && off<0x49400) || off==0x6e0e0 || (off>=0x35000 && off<0x35280));
        ++stores;
        if (stores==droppedAt) return false;
        if (off==ctl+0x18) {
            if (v==0x22400 && desktop) {
                assert(fetching && running && !reg(off));
                const unsigned row=reg(dma+0x24);
                const auto addr=reg(dma+0x14);
                assert(row>=(wire.assigned==2?1280u:1920u)*4 && !(row&63) && row<=16384);
                assert(addr==0x20000000 || addr==0x24000000 || addr==0x28000000 || addr==0x2c000000);
                ++swaps;reg(off)=v;
                return stores!=uncertainAt;
            }
            assert(v==0xc0022400 || v==0x80020000);
            if (v==0xc0022400) {
                assert(reg(ctl+0xfc)==16 && reg(ctl+0xf4)==1 && reg(ctl+0x134)==1 &&
                       reg(ctl+0x10)==0x1000000 && reg(ctl+0xc8)==2);
                assert((reg(intf+0x25c)&15)==4 && reg(intf+0x90)==0x213f && reg(intf+0x60)==0x11);
                const unsigned w=wire.assigned==2?1280:1920,h=wire.assigned==2?720:1080;
                assert(reg(dma+0x14)==0x2c000000 && reg(dma+0x24)==4*w && reg(dma)==((h<<16)|w));
                assert(reg(dma+0x30)==0x237ff && reg(dma+0x38)==0x80000000 && reg(dma+0x34)==0x03020001);
                assert(reg(lm+4)==reg(dma) && reg(lm+0x20)==0x100 && reg(lm+0x24)==0xff0000);
                assert(!reg(pp+0xe0));
            } else assert(!fetching && !reg(ctl+0xfc) && !reg(intf) && !reg(ctl+0xf4));
            reg(off)=fault==13 ? v : 0;
        } else if (off==ctl+0x110 || off==ctl+0x128 || off==ctl+0x1c) {
            assert(v==1);
        } else if (off==intf) {
            reg(off)=v;
            fetching=v!=0;
            if (fault!=12 && (fault!=14 || v)) reg(off+0x26c)=v;
        } else reg(off)=v;
        return stores!=uncertainAt;
    }
    uint32_t *dpuBuffer(unsigned bytes) {
        assert(!mem && bytes<=maxBytes && !(bytes&16383));
        mem=bytes;
        if (fault==1) return nullptr;
        return pixels+(fault==2);
    }
    bool dpuPage(unsigned j,uint64_t &v) {
        assert(j*4096<mem);
        v=0x90000000ull+(j/4)*32768+(j%4)*4096;
        if (j==12) {
            if (fault==3) return false;
            if (fault==4) v=0x8000;
            if (fault==5) v=1ull<<36;
            if (fault==6) v=0x90000000;
            if (fault==7) v+=0x1000;
        }
        if (j==13 && fault==8) v+=0x1000;
        return true;
    }
    bool dpuClean(unsigned bytes) {
        const unsigned w=wire.assigned==2?1280:1920,h=wire.assigned==2?720:1080;
        assert(bytes==mem && mem==((w*h*4+16383)&~16383u));
        if (desktop) {
            for (unsigned j=0;j<w*h;j+=16) assert(!pixels[j]);
        } else {
            assert(pixels[0]==0xffffffff && pixels[12*w+12]==0xfff1f4f6 && pixels[12*w+w/2]==0xffffffff);
            assert(pixels[12*w+w-12]==0xff172a40 && pixels[h*w-1]==0xffffffff);
        }
        for (unsigned j=w*h;j<bytes/4;++j) assert(!pixels[j]);
        cleaned=bytes;
        if (fault==25) cable=false;
        return fault!=9;
    }
    unsigned dpuMap(unsigned index,const uint64_t *pages,unsigned n) {
        assert(index==7 && cleaned && cleaned==mem && dpuOwned());
        if (n) {
            assert(!mapped && pages && n==mem/4096 && !stores);
            for (unsigned j=0;j<n;++j) assert(pages[j]==0x90000000ull+(j/4)*32768+(j%4)*4096);
            ++maps;
            mapped=n;
            if (fault==10) return 0;
            if (fault==26) cable=false;
        } else {
            assert(!pages && mapped && !fetching && !reg(intf) && !reg(intf+0x26c) &&
                   !reg(ctl+0xfc) && !reg(ctl+0x18) && !reg(ctl+0xf4) && !reg(ctl+0xc8));
            ++unmaps;
            if (fault==11) return 0;
            mapped=0;
        }
        return 0x2c000000;
    }
    bool dpuRelease() {
        assert(!release && !fetching && !mapped);
        ++release;
        if (fault==24) return false;
        mem=0;
        return true;
    }
    void delayUs(unsigned us) {
        Board::delayUs(us);
        if (fetching && running) {
            frameUs+=us;
            if (frameUs>=16667) {
                frameUs-=16667;
                if (!stuckSwap && reg(ctl+0x18)==0x22400) reg(ctl+0x18)=0;
                if (fault!=15) reg(intf+0xac)+=fault==16?12:1;
                if (fault==17) reg(mdp+0x14)=underflow;
                if (fault==18) power=false;
                if (fault==19) cable=false;
                if (fault==20) reg(0x180fc)=16;
                if (fault==21) reg(0x160f4)=4;
                if (fault==22) provider=0xdead0002;
                if (fault==23) reg(dma+0x14)=0x28000000;
            }
        }
    }
    bool restored(Screen &other) {
        if (mem || mapped || fetching || !equals(other)) return false;
        for (unsigned j=0;j<ds;++j) {
            auto &d=dregs[j];
            if (d.addr!=intf+0xac && d.addr!=mdp+0x14 && d.value!=other.reg(d.addr)) return false;
        }
        return true;
    }
};
} // namespace model
