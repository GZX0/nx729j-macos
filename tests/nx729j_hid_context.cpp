// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <initializer_list>
#include "NxHidContexts.h"

using namespace nx_usb;
using namespace nx_usb::xhci;
using namespace nx_usb::xhci::hid;
static_assert(Contexts::child(2)==0x18000 && Contexts::child(5)==0x1e000);
static_assert(Contexts::ring(3,0)==0x1b000 && Contexts::ring(3,2)==0x1b400);
static_assert(Contexts::data(4)==0x1d600 && Contexts::input(5,1)==0x1f840);
static_assert(Contexts::child(1)==dma::kBytes && Contexts::child(6)==dma::kBytes &&
              Contexts::ring(2,3)==dma::kBytes && Contexts::input(2,2)==dma::kBytes &&
              Contexts::data(~0u)==dma::kBytes);

static unsigned char memory[dma::kBytes+64],saved[sizeof memory];
static void save() { memcpy(saved,memory,sizeof memory); }
static void untouched() { assert(!memcmp(saved,memory,sizeof memory)); }
static void run(unsigned stride,unsigned ttBits) {
    Area a{memory};
    Caps c{};
    c.stride=stride; c.ports=2; c.usb2=2; c.usb3=1; c.pads=17;
    Contexts x(a,c);
    a.init(c);
    memset(memory+inCtx,0xdb,outCtx-inCtx);
    memset(memory+scratch,0x5a,sizeof memory-scratch);
    a.put(outCtx,(3u<<27)|(3u<<20));
    a.put(outCtx+4,2u<<16);
    a.put(outCtx+12,(3u<<27)|13);
    a.put(outCtx+stride,1);
    a.put(outCtx+stride+4,(64u<<16)|38);
    a.put(outCtx+stride+8,iova(control)|1);
    a.put(outCtx+stride*3,1);
    a.put(outCtx+stride*3+4,(2u<<16)|62);
    a.put(outCtx+stride*3+8,iova(parked)|1);
    save();
    assert(!x.hub(1,15,ttBits) && !x.hub(2,16,ttBits) && !x.hub(2,0,ttBits));
    assert(!x.hub(2,15,0) && !x.hub(2,15,12) && !x.hub(2,15,40));
    assert(!x.address(2,2,1,Full,ttBits));
    assert(!Contexts(Area{nullptr},c).hub(2,15,ttBits));
    Caps bad=c;
    bad.pads=18;
    assert(!Contexts(a,bad).hub(2,15,ttBits));
    bad=c;bad.stride=0xffffffff;
    assert(!Contexts(a,bad).hub(2,15,ttBits));
    untouched();
    assert(x.hub(2,15,ttBits));
    const unsigned ctx=inCtx+stride;
    assert(a.get(inCtx)==0 && a.get(inCtx+4)==1);
    assert(a.get(ctx)==((3u<<27)|(1u<<26)|(3u<<20)));
    assert(a.get(ctx+4)==((15u<<24)|(2u<<16)) && a.get(ctx+8)==((ttBits/8-1)<<16));
    assert(!a.get(ctx+12) && !a.get(inCtx+33*stride-4) && a.get(inCtx+33*stride)==0xdbdbdbdb);
    assert(!memcmp(memory+outCtx,saved+outCtx,sizeof memory-outCtx));
    memcpy(memory+outCtx,memory+ctx,12);
    assert(x.hubConfigured(2,15,ttBits) && !x.hub(2,15,ttBits));
    // A running status endpoint may leave the newest cursor on-chip.
    // Check every position and both DCS values over two traversals.
    {
        Contexts live=x;
        auto expected=0u;
        const unsigned field=outCtx+stride*3+8;
        assert(!live.statusQueued(parked,0) && !live.statusQueued(parked+16,1));
        assert(!live.statusQueued(parked,2) && !live.statusQueued(parked+1,1));
        for (unsigned cycle:{1u,0u}) {
            for (unsigned pos=0;pos<parkedSize-1;++pos) {
                assert(live.statusQueued(parked+16*pos,cycle));
                ++expected;
                for (unsigned j=0;j<2*parkedSize;++j) {
                    const auto bit=1u-(j/parkedSize), n=j%parkedSize;
                    a.put(field,iova(parked+16*n)|bit);
                    const bool seen=n+(1-bit)*(parkedSize-1)<=expected && (bit || expected>=parkedSize-1);
                    assert(live.hubConfigured(2,15,ttBits)==seen);
                    assert(x.hubConfigured(2,15,ttBits)==(j==0));
                }
            }
        }
        for (unsigned bad:{iova(parked)-16,iova(parked+16*parkedSize),iova(parked)+2,
                          iova(parked)+4,iova(parked)+8,0u,0xffffffffu}) {
            a.put(field,bad);
            assert(!live.hubConfigured(2,15,ttBits));
        }
        a.put(field,iova(parked)|1u);
        a.put(field+4,1);
        assert(!live.hubConfigured(2,15,ttBits));
        a.put(field+4,0);
    }
    a.put(outCtx,a.get(outCtx)|(1u<<25));
    assert(!x.hubConfigured(2,15,ttBits));
    a.put(outCtx,a.get(outCtx)&~(1u<<25));
    save();
    assert(!x.address(1,2,1,Full,ttBits) && !x.address(6,2,1,Full,ttBits));
    assert(!x.address(2,2,0,Low,ttBits) && !x.address(2,2,16,High,ttBits));
    assert(!x.address(2,1,1,Full,ttBits) && !x.address(2,2,1,4,ttBits));
    assert(!x.address(2,2,1,Full,ttBits==8?16:8));
    untouched();
    for (unsigned slot=2;slot<=5;++slot) {
        const unsigned speed=slot==2?Low:slot==3?High:Full;
        const unsigned port=slot+10,base=0x18000+(slot-2)*0x2000;
        const unsigned ep0=base+stride,mps=speed==High?64:8;
        save();
        assert(x.address(slot,2,port,speed,ttBits));
        assert(a.get(dcbaa+8*slot)==iova(base) && !a.get(dcbaa+8*slot+4));
        assert(!memcmp(memory+outCtx,saved+outCtx,base-outCtx));
        assert(!memcmp(memory+base+32*stride,saved+base+32*stride,sizeof memory-base-32*stride));
        for (unsigned j=0;j<32*stride;j+=4) assert(!a.get(base+j));
        assert(a.get(inCtx+4)==3 && !a.get(inCtx) && !a.get(ctx+12));
        assert(a.get(ctx)==((1u<<27)|(speed<<20)|port) && a.get(ctx+4)==(2u<<16));
        assert(a.get(ctx+8)==(speed==High?0u:1u|(port<<8)));
        assert(a.get(ctx+stride+4)==((mps<<16)|38));
        assert(a.get(ctx+stride+8)==(iova(base+0x1000)|1) && !a.get(ctx+stride+12));
        assert(a.get(ctx+stride+16)==8 && !a.get(ctx+2*stride));
        assert(!x.addressed(slot,2,port,speed));
        memcpy(memory+base,memory+ctx,2*stride);
        a.put(base+12,(2u<<27)|slot);
        a.put(ep0,1);
        assert(x.addressed(slot,2,port,speed) && !x.addressed(slot,2,port-1,speed));
        assert(!x.addressed(slot,1,port,speed) && !x.addressed(slot,2,port,4));
        save();
        assert(!x.address(slot,2,port,speed,ttBits));
        if (slot<5) assert(!x.address(slot+1,2,port,speed,ttBits));
        assert(!x.packet(slot,speed==Full?12u:16u));
        untouched();
        a.put(ep0+8,iova(base+0x1200));
        assert(!x.packet(slot,mps));
        a.put(ep0+8,iova(base+0x1012));
        assert(!x.packet(slot,mps));
        a.put(ep0+8,iova(base+0x1050));
        a.put(ep0+12,1);
        assert(!x.packet(slot,mps));
        a.put(ep0+12,0);
        if (speed==Full) {
            const unsigned updated=slot==4?16:64;
            assert(x.packet(slot,updated));
            assert(a.get(inCtx+4)==2 && !a.get(ctx) && !a.get(ctx+stride));
            assert(a.get(ctx+stride+4)==((updated<<16)|38) && !a.get(ctx+stride+12));
            assert(a.get(ctx+stride+8)==iova(base+0x1050));
            a.put(ep0+4,a.get(ctx+stride+4));
            assert(x.addressed(slot,2,port,speed));
        }
        Endpoint eps[2]={{0,Keyboard,0x8f,8,speed==High?16u:255u},{7,Mouse,0x81,3,10}};
        const unsigned count=slot==4?1:2;
        save();
        assert(!x.configure(slot,nullptr,1) && !x.configure(slot,eps,0) && !x.configure(slot,eps,3));
        Endpoint badEps[2]={eps[0],eps[1]};
        badEps[1].address=0x8f; assert(!x.configure(slot,badEps,2));
        badEps[1]=eps[1];badEps[1].protocol=Keyboard; assert(!x.configure(slot,badEps,2));
        badEps[1]=eps[1];badEps[1].interface=0; assert(!x.configure(slot,badEps,2));
        badEps[0].packet=7; assert(!x.configure(slot,badEps,1));
        badEps[0]=eps[0];badEps[0].interval++; assert(!x.configure(slot,badEps,1));
        badEps[0]=eps[0];badEps[0].address=0x01; assert(!x.configure(slot,badEps,1));
        untouched();
        assert(x.configure(slot,eps,count));
        assert(!memcmp(memory+outCtx,saved+outCtx,sizeof memory-outCtx));
        assert(a.get(inCtx+4)==(0x80000001u|(count==2?8u:0u)));
        assert((a.get(ctx)>>27)==31 && !a.get(ctx+12) && !a.get(ctx+stride+4));
        assert(a.get(ctx+8)==(speed==High?0u:1u|(port<<8)));
        memcpy(memory+base,memory+ctx,12);
        a.put(base+12,(3u<<27)|slot);
        for (unsigned i=0;i<count;++i) {
            const unsigned id=i?3:31,src=ctx+id*stride,dst=base+id*stride;
            const unsigned packet=i?3:8,interval=speed==High?(i?9:15):(i?6:10);
            assert(a.get(src)==(interval<<16) && a.get(src+4)==((packet<<16)|62));
            assert(a.get(src+8)==(iova(base+0x1200+i*0x200)|1) && !a.get(src+12));
            assert(a.get(src+16)==((packet<<16)|packet));
            memcpy(memory+dst,memory+src,stride);
            a.put(dst,a.get(dst)|1u);
        }
        assert(x.configured(slot,eps,count) && !x.configure(slot,eps,count));
        const unsigned irq=base+31*stride;
        a.put(irq+8,iova(base+0x1400)|1); assert(!x.configured(slot,eps,count));
        a.put(irq+8,iova(base+0x1200)|1);
        a.put(irq+12,1); assert(!x.configured(slot,eps,count)); a.put(irq+12,0);
        a.put(base+8,a.get(base+8)^1); assert(!x.configured(slot,eps,count));
        a.put(base+8,a.get(base+8)^1);
        a.put(dcbaa+8*slot,iova(outCtx)); assert(!x.configured(slot,eps,count));
        a.put(dcbaa+8*slot,iova(base)); assert(x.configured(slot,eps,count));
    }
    for (unsigned i=scratch;i<0x18000;++i) assert(memory[i]==0x5a);
    for (unsigned i=dma::kBytes;i<sizeof memory;++i) assert(memory[i]==0x5a);
}
int main() {
    for (unsigned bits=8;bits<=32;bits+=8) {
        run(32,bits);run(64,bits);
    }
}
