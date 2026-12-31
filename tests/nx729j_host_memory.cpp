// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise XNU allocation/pinning under simulated IOKit. See the sibling
// test for the production ARM64 build (real assembly and XNU entry).
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "nx729j_usb_fixture.h"
using IOOptionBits=unsigned;
using IOByteCount=size_t;
using vm_offset_t=uintptr_t;
enum { kIODirectionInOut=3, kIOMemoryPhysicallyContiguous=4, kIOMemoryMapperNone=8,
       kIOReturnSuccess=0, kIOMapAnywhere=1, kIOMapInhibitCache=2, VM_WIMG_DEFAULT=0,
       PAGE_SIZE=16384, PAGE_SHIFT=14 };
extern "C" { volatile int32_t nx_wifi_dma_status, nx_acm_status[7]; }
static void *kernel_task;
static bool holding;
static unsigned count, pins, completions, releases, mapCalls, drops, segments, barriers, lines;
static bool running;
static unsigned char mmio[0xd0000+0x4000];
static uint32_t *const regs=reinterpret_cast<uint32_t *>(aligned(mmio));
enum Fault { normal, noWifi, gadget, noData, noTables, pinFail, spanShort, remapped, badAlias,
             nonCached, noMap, smallMap, noLock, stolen, lostPin };
static Fault fault;
static void cleanLine(const void *p) {
    assert(holding && p==reinterpret_cast<uint8_t *>(tables)+64*lines);
    ++lines;
}
static void dsb() { assert(holding); ++barriers; }
static void IODelay(unsigned) { assert(false); }
static void zeroPages(void *p,size_t bytes) { assert(!holding); memset(p,0,bytes); }
extern "C" vm_offset_t ml_vtophys(vm_offset_t va) {
    const uintptr_t d=va-uintptr_t(data),t=va-uintptr_t(tables);
    if (d<kBytes) return dataPa+d+unsigned(fault==badAlias && d==0x19000);
    assert(t<kTableBytes);
    return rootPa+t+unsigned(fault==lostPin && t==0x3000 && barriers>=17);
}
extern "C" unsigned int pmap_cache_attributes(unsigned int page) {
    return unsigned(fault==nonCached && page==(rootPa>>PAGE_SHIFT));
}
struct IOBufferMemoryDescriptor {
    unsigned n;
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *,unsigned opts,unsigned len,unsigned align) {
        static IOBufferMemoryDescriptor descriptors[2];
        assert(!holding && count<2 && opts==15 && align==PAGE_SIZE && len==(count?kTableBytes:kBytes));
        if ((!count && fault==noData) || (count && fault==noTables)) return nullptr;
        descriptors[count].n=len;
        return &descriptors[count++];
    }
    unsigned getLength() { return n; }
    int prepare() {
        assert(!holding);
        if (fault==pinFail && n==kTableBytes) return 1;
        ++pins; return 0;
    }
    void *getBytesNoCopy() { return n==kBytes?static_cast<void *>(data):static_cast<void *>(tables); }
    uint64_t getPhysicalSegment(unsigned offset,IOByteCount *span,unsigned opts) {
        assert(!holding && offset<n && !(offset&4095) && opts==8);
        ++segments;
        // Contiguous allocation reported in distinct 16K UPL segments.
        *span=PAGE_SIZE-(offset&(PAGE_SIZE-1));
        if (fault==spanShort && offset==0x7000) *span=4095;
        return (n==kBytes?dataPa:rootPa)+offset+unsigned(fault==remapped && offset==0x15000)*4096;
    }
    void complete() { assert(!holding); ++completions; }
    void release() { assert(!holding); ++releases; }
};
struct IOMemoryMap {
    unsigned getLength() { return fault==smallMap?0x4000:0xd0000; }
    uintptr_t getVirtualAddress() { return uintptr_t(regs); }
    void release() { assert(!holding); ++drops; }
};
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t pa,unsigned n) {
        static IODeviceMemory dev;
        assert(!holding && pa==0x15000000 && n==0xd0000);
        return &dev;
    }
    IOMemoryMap *map(unsigned mode) {
        static IOMemoryMap map;
        assert(!holding && mode==3); ++mapCalls;
        return fault==noMap?nullptr:&map;
    }
    void release() { assert(!holding); }
};
static auto sm8550_apps_smmu_lock=+[]() {
    assert(!holding && !running);
    holding=fault!=noLock;
    return holding;
};
static auto sm8550_apps_smmu_unlock=+[]() { assert(holding); holding=false; };
#include "NxHostDma.h"

static void check(Fault f) {
    fault=f;
    count=pins=completions=releases=mapCalls=drops=segments=barriers=lines=0;
    nx_wifi_dma_status=f==noWifi?1:2;
    nx_acm_status[0]=f==gadget?2:0;
    memset(regs,0,0xd0000);
    regs[0]=0x2c0406; regs[8]=0x4c017e69; regs[9]=0x60000046; regs[10]=0x5111;
    regs[0x800/4]=0x80001401; regs[0xc00/4]=1;
    regs[0x1004/4]=0x1f301; regs[0x1804/4]=1;
    regs[0x81000/4]=0xc00027; regs[0x81024/4]=0x10008;
    regs[0x808/4]=0x80000060; regs[0xc08/4]=68;
    if (fault==stolen) regs[0x804/4]=0x80000040;
    HostDma dma;
    auto held=[](void *p){return p==regs;};
    auto idle=[](void *){return !running;};
    const bool ok=dma.prepare(1,regs,held,idle);
    assert(!holding && ok==(f==normal) && !dma.prepare(1,regs,held,idle));
    if (f==normal || f==lostPin) {
        assert(count==2 && pins==2 && !completions && !releases && !drops && dma.retained());
        assert(mapCalls==1 && segments==38 && lines==256 && barriers==17);
        assert(regs[0x804/4]==0x80000040 && regs[0xc04/4]==3);
        if (f==lostPin) { assert(dma.status()==-19); return; }
        running=true;
        assert(dma.ready() && !dma.lockStream() && !holding);
        running=false;
        assert(dma.lockStream() && !dma.lockStream());
        assert(dma.verifyMapped(dma,dma.reservation(),dma.window(),dma.config()));
        dma.unlockStream();
        assert(!holding && segments==38 && barriers==17);
    } else {
        assert(count==releases && pins==completions && !dma.ready() && !dma.retained());
        assert(!lines && !barriers && mapCalls==drops+unsigned(f==noMap));
    }
}
int main() {
    for (unsigned f=normal;f<=lostPin;++f) check(Fault(f));
}
