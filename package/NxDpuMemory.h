// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private diagnostic surface. The only mapping API is the already
// installed NativeUfs display domain. Its lock covers table writes and
// TLBI. No USB DMA, arbitrary user memory, stack page lists or PTE access.
#pragma once
#include "NxDpuScan.h"
extern "C" uint32_t native_ufs_dpu_map(unsigned,const uint64_t *,unsigned) __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_dpu_state __attribute__((weak_import));
namespace nx_dpu {
class Memory {
    IOBufferMemoryDescriptor *buffer=nullptr;
    uint8_t *ptr=nullptr;
    unsigned bytes=0;
    bool prepared=false,listed=false,clean=false;
public:
    unsigned dpuProvider() const {
        if (!&native_ufs_dpu_map || !&native_ufs_dpu_state) return 0;
        return __atomic_load_n(&native_ufs_dpu_state,__ATOMIC_ACQUIRE);
    }
    uint32_t *dpuBuffer(unsigned n) {
        if (PAGE_SIZE!=tile || buffer || !n || n>maxBytes || n%tile ||
            (dpuProvider()&0xffffff00u)!=0x80000000) return nullptr;
        // A scattered UPL is fine. The display domain supplies contiguous
        // device addresses at 4K granularity within a full 16K kernel page.
        const IOOptionBits opts=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryMapperNone);
        buffer=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,opts,n,tile);
        if (!buffer || buffer->getLength()!=n || buffer->prepare()!=kIOReturnSuccess) return nullptr;
        prepared=true;
        ptr=static_cast<uint8_t *>(buffer->getBytesNoCopy());
        if (!ptr || (uintptr_t(ptr)&(tile-1))) return nullptr;
        bytes=n;
        return reinterpret_cast<uint32_t *>(ptr);
    }
    bool dpuPage(unsigned j,uint64_t &pa) {
        if (!prepared || !bytes || j>=bytes/4096 || listed || clean) return false;
        const unsigned off=j*4096;
        IOByteCount span=0;
        pa=buffer->getPhysicalSegment(off,&span,kIOMemoryMapperNone);
        return span>=4096 && !(pa&4095) && pa>=0x80000000 && pa<(UINT64_C(1)<<36) &&
            ml_vtophys(uintptr_t(ptr+off))==pa &&
            pmap_cache_attributes(unsigned(pa>>PAGE_SHIFT))==VM_WIMG_DEFAULT;
    }
    bool dpuClean(unsigned n) {
        if (!prepared || !n || n!=bytes || listed || clean) return false;
        for (unsigned i=0;i<n;i+=64)
            __asm__ volatile ("dc cvac, %0" :: "r"(ptr+i) : "memory");
        __asm__ volatile ("dsb ish" ::: "memory");
        clean=true;
        return true;
    }
    unsigned dpuMap(unsigned index,const uint64_t *pages,unsigned n) {
        if (index!=slot || !clean || !prepared || (dpuProvider()&0xffffff00u)!=0x80000000) return 0;
        if (listed ? (n!=0 || pages) : (!pages || n!=bytes/4096)) return 0;
        // Keep a descriptor permanently pinned after an unclear TLB
        // completion, even when this is the first map of the slot.
        listed=true;
        const unsigned out=native_ufs_dpu_map(index,pages,n);
        if (out!=address) return 0;
        if (!n) listed=false;
        return out;
    }
    bool dpuRelease() {
        if (listed || (prepared && buffer->complete()!=kIOReturnSuccess)) return false;
        if (buffer) buffer->release();
        *this={};
        return true;
    }
};
} // namespace nx_dpu
