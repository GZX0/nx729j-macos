// SPDX-License-Identifier: BSD-2-Clause-Patent
// In-memory IOBufferMemoryDescriptor and NativeUfs display domain. The
// descriptor adapter in NxDpuMemory.h runs unchanged apart from cache ops.
#pragma once
#include "nx729j_dpu_board.h"
static model::Screen *scanModel;
using IOByteCount=uint64_t;
using IOOptionBits=unsigned;
static constexpr unsigned kIODirectionInOut=1,kIOMemoryMapperNone=2,kIOReturnSuccess=0;
static constexpr unsigned kernel_task=0xf00d,PAGE_SIZE=16384,PAGE_SHIFT=14,VM_WIMG_DEFAULT=4;
static unsigned descriptorFault,cleanTo;
static bool wired,acquired;
static unsigned native_ufs_dpu_state=0x80000003;
static uint64_t testPage(unsigned offset) {
    return 0x90000000ull+(offset/16384)*32768+offset%16384;
}
struct IOBufferMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(unsigned task,unsigned options,unsigned bytes,unsigned alignment) {
        static IOBufferMemoryDescriptor descriptor;
        assert(task==kernel_task && options==3 && alignment==PAGE_SIZE && scanModel && !acquired && !wired);
        if (descriptorFault==1) return nullptr;
        assert(scanModel->dpuBuffer(bytes)==model::pixels);
        acquired=true;
        return &descriptor;
    }
    unsigned getLength() const {assert(acquired); return scanModel->mem-(descriptorFault==2);}
    int prepare() {assert(acquired && !wired); if (descriptorFault==3) return 1; wired=true;return 0;}
    void *getBytesNoCopy() {assert(wired);return model::pixels+(descriptorFault==4);}
    uint64_t getPhysicalSegment(unsigned off,IOByteCount *span,unsigned opts) {
        assert(wired && off<scanModel->mem && !(off&4095) && opts==kIOMemoryMapperNone);
        *span=off==8192 && descriptorFault==5 ? 4095 : PAGE_SIZE-off%PAGE_SIZE;
        return testPage(off);
    }
    int complete() {
        assert(acquired && wired && !scanModel->mapped);
        if (descriptorFault==8) return 1;
        wired=false;
        return 0;
    }
    void release() {
        assert(acquired && !wired && !scanModel->mapped && scanModel->dpuRelease());
        acquired=false;
    }
};
static uint64_t ml_vtophys(uintptr_t p) {
    const auto off=p-uintptr_t(model::pixels);
    assert(wired && !(off&4095) && off<scanModel->mem);
    return testPage(unsigned(off))+(descriptorFault==6?4096:0);
}
static unsigned pmap_cache_attributes(unsigned page) {
    assert(wired && page>=0x90000000/16384);
    return descriptorFault==7 ? 0 : VM_WIMG_DEFAULT;
}
static void scanClean(uint8_t *p) {
    assert(wired && p==reinterpret_cast<uint8_t *>(model::pixels)+cleanTo && cleanTo<scanModel->mem);
    cleanTo+=64;
}
static void scanSync() {
    assert(wired && cleanTo==scanModel->mem && scanModel->dpuClean(cleanTo));
    cleanTo=0;
}
static bool testXhcSimultaneous;
static unsigned testMap(unsigned slot,const uint64_t *pages,unsigned count) {
    assert(wired && !M::locked && M::writes==(testXhcSimultaneous?16u:0u));
    return scanModel->dpuMap(slot,pages,count);
}
static auto native_ufs_dpu_map=&testMap;
