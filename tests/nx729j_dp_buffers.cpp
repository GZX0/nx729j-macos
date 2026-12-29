// SPDX-License-Identifier: BSD-2-Clause-Patent
// Actual external-display mapping methods with an instrumented SMMU and
// IOKit reference counts. No interaction with the target or a real IOMMU.
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include "ShengDp.h"
#include "NxDpMode.h"

constexpr unsigned PAGE_SIZE=16384,kIOReturnSuccess=0,kIODirectionInOut=1;
constexpr unsigned kIOMemoryMapperNone=0,kernel_task=0;
using IOByteCount=uint64_t;
using addr64_t=uint64_t;
using IOOptionBits=unsigned;
struct OSObject {
    unsigned refs=1;
    void retain() { assert(refs); ++refs; }
    void release() { assert(refs); --refs; }
};
struct IOMemoryDescriptor:OSObject {
    uint64_t length=0x2000,physical=0x40000000,segment=0;
    unsigned pins=0;
    uint64_t getLength() { return length; }
    unsigned prepare() { ++pins; return 0; }
    void complete() { assert(pins); --pins; }
    addr64_t getPhysicalSegment(IOByteCount off,IOByteCount *n,unsigned) {
        assert(off<length);
        *n=segment ? segment : length-off;
        return physical+off;
    }
};
struct IOBufferMemoryDescriptor:IOMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(unsigned,unsigned,uint32_t n,uint32_t);
    void *getBytesNoCopy() { return this; }
};
static IOBufferMemoryDescriptor scratch;
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(unsigned,unsigned,uint32_t n,uint32_t) {
    assert(!scratch.refs);
    scratch={};
    scratch.length=n;
    return &scratch;
}
#define bzero(p,n) do {assert((p)==&scratch && (n)==scratch.length);} while (0)
#define OSSafeReleaseNULL(p) do { if(p) { (p)->release(); (p)=nullptr; } } while(0)
void IOLog(const char *,...) {}
void extCleanDcachePoC(uintptr_t,uint32_t) {}
static struct {
    unsigned calls,failMap,failClear,wrongSlot,cleared,mostRecent;
    uint32_t pages[16];
} hw;
static uint32_t translation=0x80000003;
uint32_t mockMap(unsigned slot,const uint64_t *pages,unsigned n) {
    ++hw.calls;
    assert(slot>=4 && slot<=7 && n<=8192 && (n!=0)==bool(pages));
    hw.mostRecent=slot;
    const unsigned prev=hw.pages[slot];
    hw.pages[slot]=n; // provider changes this even on failed sync
    if (n) {
        for(unsigned i=0;i<n;++i) assert(pages[i] && !(pages[i]&0xfff) && pages[i]<(1ull<<36));
        if(hw.failMap) { --hw.failMap; return 0; }
        if(hw.wrongSlot) { --hw.wrongSlot; return 0x10000000; }
    } else {
        ++hw.cleared;
        if (prev && hw.failClear) { --hw.failClear; return 0; }
    }
    return 0x10000000+(slot<<26);
}
static auto mapPtr=&mockMap;
static auto statePtr=&translation;
#define native_ufs_dpu_map (*mapPtr)
#define native_ufs_dpu_state (*statePtr)
#include "nx_slots0.inc"
#ifdef NX_UFS_LAYOUT
#include "nx_layout.inc"
static_assert(kDpuSmmuSlots==16 && kDpuSmmuWritebackSlot==12 && kExtMaxPages<=kDpuSmmuSlotPages);
static_assert(nx_dp_mode::window(4)==kDpuSmmuWindow+kExtSmmuSlotBase*kDpuSmmuSlotBytes);
static_assert(nx_dp_mode::window(7)==kDpuSmmuWindow+kExtScratchSlot*kDpuSmmuSlotBytes);
static_assert(kExtSmmuSlotBase+kExtDirectSlots==kExtScratchSlot);
#endif
struct Screen {
#include "nx_slots1.inc"
};
static uint64_t pages[kExtMaxPages];

int main() {
    Screen d{};
    d.pageList=pages;
    d.shownSlot=d.pendingSlot=-1;
    scratch.refs=0;
    OSObject a{},b{},c{},e{};
    IOMemoryDescriptor first{},second{},third{},last{};
    const uint32_t badStates[]={0u,1u,0xdead0001u,0xdead0002u,0xffffffffu};
    for(auto code:badStates) {
        translation=code;
        assert(!d.ensureScratch(3840,2160));
        assert(d.mapDirectSlot(&a,&first)==-1);
    }
    translation=0x80000003;
    assert(hw.calls==0 && !scratch.refs && !first.pins);
    assert(!d.ensureScratch(0xfffffffe,2160));
    assert(d.ensureScratch(3840,2160) && d.scratchIova==0x2c000000 && scratch.refs);
    assert(d.ensureScratch(3840,2160) && hw.calls==1);
    assert(d.ensureScratch(1920,1080) && hw.calls==3 && scratch.refs==1);
    assert(d.releaseScratch() && hw.calls==4 && !scratch.refs);
    hw.failMap=1;
    assert(!d.ensureScratch(1920,1080) && hw.calls==6 && !scratch.refs);
    hw.wrongSlot=1;
    assert(!d.ensureScratch(1920,1080) && hw.calls==8 && !scratch.refs);
    assert(d.ensureScratch(1280,720) && hw.calls==9);
    hw.failClear=1;
    assert(!d.ensureScratch(1920,1080) && hw.calls==10);
    assert(!d.scratchIova && scratch.refs==1 && !extSlotAvailable(7));
    assert(!d.releaseScratch() && !d.ensureScratch(1280,720) && hw.calls==10 && scratch.refs==1);
    first.physical=(1ull<<36)-4096;
    assert(d.mapDirectSlot(&a,&first)<0 && !first.pins && hw.calls==10);
    first.physical=0x40000000;
    first.segment=1;
    assert(d.mapDirectSlot(&a,&first)<0 && !first.pins && hw.calls==10);
    first.segment=UINT64_MAX; // clamp to allocation instead of wrapping at the last page
    hw.failMap=1;
    assert(d.mapDirectSlot(&a,&first)<0 && !first.pins && hw.calls==12);
    hw.wrongSlot=1;
    assert(d.mapDirectSlot(&a,&first)<0 && !first.pins && hw.calls==14);
    const int i=d.mapDirectSlot(&a,&first);
    assert(i>=0 && first.pins==1 && a.refs==2 && first.refs==2);
    assert(d.mapDirectSlot(&a,&first)==i && first.pins==1 && hw.calls==15);
    d.shownSlot=i;
    const int j=d.mapDirectSlot(&b,&second);
    assert(j>=0 && j!=i);
    d.pendingSlot=j;
    const int k=d.mapDirectSlot(&c,&third);
    assert(k>=0 && k!=i && k!=j);
    assert(d.mapDirectSlot(&e,&last)==k && !third.pins && third.refs==1 && c.refs==1);
    hw.failClear=1;
    assert(d.mapDirectSlot(&c,&third)<0 && last.pins==1 && last.refs==2);
    assert(!extSlotAvailable(4+k) && d.mapDirectSlot(&e,&last)<0);
    d.releaseDirectSlots();
    assert(!first.pins && !second.pins && last.pins==1 && e.refs==2);
    const auto calls=hw.calls;
    d.releaseDirectSlots();
    assert(hw.calls==calls && last.pins==1);
    hw.failMap=hw.failClear=1;
    assert(d.mapDirectSlot(&b,&second)<0);
    assert(second.pins==1 && second.refs==2 && b.refs==2);
    const auto failed=hw.mostRecent;
    assert(!extSlotAvailable(failed));
    d.releaseDirectSlots();
    assert(hw.calls==calls+2 && second.pins==1);
    Screen next{};
    next.pageList=pages;
    next.shownSlot=next.pendingSlot=-1;
    assert(!next.ensureScratch(1280,720) && scratch.refs==1);
    const int remaining=next.mapDirectSlot(&a,&first);
    assert(remaining>=0 && remaining!=k && unsigned(remaining+4)!=failed && first.pins==1);
    next.releaseDirectSlots();
    assert(!first.pins && last.pins==1 && second.pins==1 && hw.calls==calls+4);
}
