// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J DWC3 host, SID 0x40. A live phone has other Apps SMMU clients.
// Give the host a new translation bank, private VMID and ASID, two
// pinned allocations, and exactly 32 pages. No global writes, no UFS
// callback pointer and no use of the Wi-Fi DMA pool or gadget mapping.
#pragma once
#include "NxUsbStream.h"
#include "NxWifiSelect.h"

namespace nx_usb::dma {
// One immutable domain per boot, in permanent storage. The owner
// must hold DWC3/PHY exclusivity, exclude suspend and retain controller
// mappings. Both callbacks are non-sleeping and independent of this
// object and the SMMU lock. halted() checks either the device mode
// DCTL.RUN_STOP=0 + DSTS.DEVCTRLHLT or host mode RS=0 + HCHalted.
// Do not switch roles inside prepare(). The owner may switch to host
// after success and must recheck this mapping before starting the xHC.
template<class Hardware>
class HostDomain final {
    using Check=bool (*)(void *);
    Hardware hw{};
    void *client=nullptr;
    Check held=nullptr, halted=nullptr;
    nx_wifi::Selection pick{};
    Window area{};
    Config plan{};
    uint32_t ctl=0, tcr2=0;
    bool locked=false, retain=false;
    int result=0;

    bool active() const { return client && held(client); }
    bool stopped() const { return active() && halted(client); }
    bool read(unsigned off,uint32_t &v) {
        if (!locked || !active() || (off&3) || off>=0xc6000) return false;
        // IDR0.ATOSNS: no ATS1PR, ATSR or PAR accesses.
        if (off>=0x80000) {
            switch (off&4095) {
            case 0: case 0x10: case 0x20: case 0x24: case 0x28: case 0x2c:
            case 0x30: case 0x34: case 0x38: case 0x3c: case 0x58: case 0x7f4: break;
            default: return false;
            }
        } else if (off!=0 && off!=0x20 && off!=0x24 && off!=0x28 &&
                   !(off>=0x800 && off<0x800+105*4) && !(off>=0xc00 && off<0xc00+105*4) &&
                   !(off>=0x1000 && off<0x1000+70*4) && !(off>=0x1800 && off<0x1800+70*4))
            return false;
        return hw.load(off,v) && v!=UINT32_MAX;
    }
    bool same(unsigned off,uint32_t expected) {
        uint32_t v=0;
        return read(off,v) && v==expected;
    }
    bool clean(bool va64) {
        uint32_t fsr=0;
        return read(base()+0x58,fsr) && nx_wifi::survey::faultFree(fsr) &&
               (!va64 || !fsr || fsr==0x400);
    }
    unsigned base() const { return 0x80000+pick.bank*4096; }
    nx_wifi::Selection survey(const nx_wifi::Selection *owner=nullptr,unsigned phase=0) {
        auto get=[&](unsigned reg,uint32_t &word) { return read(reg,word); };
        return nx_wifi::survey::scan<kSid>(get,owner,phase);
    }
    bool unchanged() {
        const auto b=survey();
        return b.state==2 && b.slot==pick.slot && b.bank==pick.bank && b.asid==pick.asid &&
               b.vmid==pick.vmid && b.control==pick.control && b.initialCtl==pick.initialCtl;
    }
    bool verify(unsigned phase,bool streaming=false) {
        const unsigned cb=base();
        uint32_t lo=0,hi=0;
        // Re-scan foreign slots and bank tags at each publication step.
        // Validate actual tables from the read-back root, without using
        // a hardware-supplied PA as a pointer.
        return phase<=2 && (streaming ? phase==2 && ready() : stopped()) &&
               survey(&pick,phase).state==2 &&
               same(0x1000+4*pick.bank,plan.cbar) && same(0x1800+4*pick.bank,1) &&
               same(cb,ctl) && same(cb+0x10,tcr2) && same(cb+0x30,plan.tcr) &&
               same(cb+0x28,0) && same(cb+0x2c,0) && same(cb+0x38,plan.mair) &&
               same(cb+0x3c,0) && same(cb+0x7f4,0) && clean(true) &&
               read(cb+0x20,lo) && read(cb+0x24,hi) &&
               detail::walkWireTables(*this,area,plan,(uint64_t(hi)<<32)|lo) &&
               clean(true) && (streaming ? ready() : stopped());
    }
    int publish(uint64_t generation) {
        static_assert(kSid==0x40 && kIova+kBytes<=nx_wifi::dmaBase);
        pick=survey();
        if (pick.state!=2) return pick.state;
        if (pick.slot>=105 || pick.slot==2 || !nx_wifi::survey::eligible(pick.bank) ||
            !pick.asid || pick.asid>255 || !pick.vmid || pick.vmid>255 || !unchanged()) return -10;
        const unsigned b=pick.bank, cb=base(), smr=0x800+4*pick.slot;
        const unsigned attr=0x1000+4*b;
        Page first{},root{};
        area=hw.window();
        if (!area.data || !area.tables || area.bytes!=kBytes || area.tableBytes!=kTableBytes ||
            !page(area.data,first) || !page(area.tables,root) || (root.pa>>36) ||
            ((uintptr_t(area.tables)|uintptr_t(area.data)|root.pa|first.pa)&0x3fff) ||
            detail::overlaps(uintptr_t(area.tables),kTableBytes,uintptr_t(area.data),kBytes))
            return -11;
        // EPD1=1, TG1=4K, T1SZ=32. MAIR[1] is coherent WB. See
        // NxWifiStream.h for SM8550 SCTLR/TBI readback variations.
        plan={generation,first.pa,root.pa|(uint64_t(pick.asid)<<48),kSid,kIova,kBytes,
              0x80a03020,0x38001,0xff44,0xc01027,0x1f300|pick.vmid,1};
        for (unsigned i=0;i<kTableBytes/8;++i) area.tables[i]=detail::descriptor(plan,i);
        if (!detail::walkWireTables(*this,area,plan,plan.ttbr0) || !hw.cleanTables() ||
            !detail::walkWireTables(*this,area,plan,plan.ttbr0)) return -12;
        if (!unchanged() || !same(cb,pick.initialCtl) || !clean(false) ||
            !same(cb+0x7f4,0) || !stopped()) return -13;
        // A failed store may have reached the controller. Keep all
        // mappings, references and buffers until reset from this point.
        retain=true;
        auto write=[&](unsigned off,uint32_t value) {
            return locked && stopped() && hw.store(off,value);
        };
        auto put=[&](unsigned off,uint32_t value) { return write(off,value) && same(off,value); };
        if (!put(cb,0) || !put(0x1800+4*b,1) || !put(attr,plan.cbar)) return -14;
        if (!write(cb+0x10,plan.tcr2) || !read(cb+0x10,tcr2) ||
            (tcr2!=plan.tcr2 && tcr2!=0x38061) || !put(cb+0x30,plan.tcr) ||
            !put(cb+0x20,uint32_t(plan.ttbr0)) || !put(cb+0x24,uint32_t(plan.ttbr0>>32)) ||
            !put(cb+0x28,0) || !put(cb+0x2c,0) || !put(cb+0x38,plan.mair) ||
            !put(cb+0x3c,0)) return -15;
        // Only this unshared context, no global TLB operation.
        if (!same(attr,plan.cbar) || !write(cb+0x618,0) || !write(cb+0x7f0,0)) return -16;
        for (unsigned n=0; ;++n) {
            uint32_t busy=0;
            if (n==1000 || !read(cb+0x7f4,busy) || (busy&~1u)) return -16;
            if (!busy) break;
            hw.delay();
        }
        uint32_t pending=0;
        if (!read(cb,pending) || (pending&~6u) || !same(cb+0x10,tcr2) ||
            !clean(true) || !write(cb,plan.sctlr) || !read(cb,ctl) ||
            (ctl!=plan.sctlr && ctl!=0xc00027 && ctl!=0x1027 && ctl!=0x27) ||
            !verify(0)) return -17;
        if (!same(smr,0) || !put(0xc00+4*pick.slot,b) || !verify(1)) return -18;
        if (!same(smr,0) || !put(smr,0x80000000u|kSid) || !verify(2)) return -19;
        return 2;
    }
public:
    HostDomain()=default;
    HostDomain(const HostDomain &)=delete;
    HostDomain &operator=(const HostDomain &)=delete;
    [[nodiscard]] bool prepare(uint64_t generation,void *owner,Check lease,Check idle) {
        if (result) return false;
        result=-20;
        if (!generation || !owner || !lease || !idle) return false;
        client=owner; held=lease; halted=idle;
        if (!stopped()) return false;
        result=-21;
        if (hw.prepare()) {
            result=-22;
            if (acquire()) {
                result=publish(generation);
                unlockStream();
            }
        }
        if (!retain) hw.discard();
        if (result==2 && !stopped()) result=-23;
        return result==2;
    }
    int status() const { return result; }
    bool retained() const { return retain; }
    bool ready() const { return result==2 && active(); }
    Window window() const { return area; }
    const Config &config() const { return plan; }
    Reservation reservation() const { return {pick.slot,pick.bank}; }
    HostDomain &stream() { return *this; }
    bool owns(Window w,const Config &c,Reservation r) const {
        return ready() && r.slot==pick.slot && r.bank==pick.bank &&
               w.data==area.data && w.bytes==area.bytes && w.tables==area.tables &&
               w.tableBytes==area.tableBytes && plan.generation==c.generation &&
               plan.dataPa==c.dataPa && plan.ttbr0==c.ttbr0 && plan.sid==c.sid &&
               plan.iova==c.iova && plan.bytes==c.bytes && plan.tcr==c.tcr &&
               plan.tcr2==c.tcr2 && plan.mair==c.mair && plan.sctlr==c.sctlr &&
               plan.cbar==c.cbar && plan.cba2r==c.cba2r;
    }
    bool page(const void *p,Page &out) { return active() && (locked || ready()) && hw.page(p,out); }
    // Read-only heartbeat for an already running xHC. The platform
    // verifies the running controller before and after, outside the SMMU
    // lock. Preserve the ability to clear Run/Stop even after a failure.
    [[nodiscard]] bool checkActive() {
        if (!ready() || locked || !hw.lock()) return false;
        locked=true;
        const bool ok=verify(2,true);
        unlockStream();
        return ok && ready();
    }
    bool lockStream() { return ready() && acquire(); }
    void unlockStream() {
        if (locked) { locked=false; hw.releaseLock(); }
    }
    [[nodiscard]] bool verifyMapped(HostDomain &owner,Reservation r,Window w,const Config &c) {
        if (this!=&owner || !locked || !owns(w,c,r)) return false;
        if (verify(2)) return true;
        result=-24;
        return false;
    }
    // The same exclusively held USB2 controller completed HCRST. Do not
    // allocate, unmap or change the stream. Only advance the software
    // generation after re-walking the stopped domain under the SMMU lock.
    [[nodiscard]] bool advance(void *owner,uint64_t prior,uint64_t next) {
        if (owner!=client || !retain || prior!=plan.generation || next<=prior ||
            next>=UINT32_MAX || !lockStream()) return false;
        const bool ok=verify(2);
        if (ok) plan.generation=next;
        else result=-24;
        unlockStream();
        return ok && stopped();
    }
private:
    bool acquire() {
        if (locked || !stopped() || !hw.lock()) return false;
        locked=true;
        if (stopped()) return true;
        unlockStream();
        return false;
    }
};
} // namespace nx_usb::dma

#if defined(__APPLE__) && defined(__aarch64__) && defined(KERNEL)
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/task.h>
#include <vm/memory_types.h>
#include "AppsSmmuLock.h"
extern "C" unsigned int pmap_cache_attributes(unsigned int);
extern "C" vm_offset_t ml_vtophys(vm_offset_t);
extern "C" volatile int32_t nx_wifi_dma_status;
extern "C" volatile int32_t nx_acm_status[7];

namespace nx_usb::dma {
class HostMemory final {
    friend class HostDomain<HostMemory>;
    struct Buffer {
        IOBufferMemoryDescriptor *md=nullptr;
        uint8_t *ptr=nullptr;
        uint64_t pa=0;
        unsigned bytes=0;
        bool prepared=false;
        bool allocate(unsigned n) {
            const IOOptionBits opts=IOOptionBits(kIODirectionInOut)|
                IOOptionBits(kIOMemoryPhysicallyContiguous)|IOOptionBits(kIOMemoryMapperNone);
            md=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,opts,n,kTableBytes);
            if (!md || md->getLength()!=n || md->prepare()!=kIOReturnSuccess) return false;
            prepared=true;
            ptr=static_cast<uint8_t *>(md->getBytesNoCopy());
            IOByteCount span=0;
            pa=md->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
            if (!ptr || span<PAGE_SIZE || pa<0x80000000 || pa>(uint64_t(1)<<36)-n ||
                ((uintptr_t(ptr)|pa)&0x3fff)) return false;
            bytes=n;
            // Only query IOKit descriptors before taking the SMMU lock.
            // Segments can end at a UPL boundary even when physically
            // contiguous. The prepared descriptor pins all pages until
            // complete(), which is forbidden after the first store.
            for (unsigned off=0;off<n;off+=4096) {
                Page p{};
                span=0;
                if (md->getPhysicalSegment(off,&span,kIOMemoryMapperNone)!=pa+off ||
                    span<4096 || !page(ptr+off,p)) return false;
            }
            bzero(ptr,n);
            return true;
        }
        bool page(const void *p,Page &out) {
            const auto off=uintptr_t(p)-uintptr_t(ptr);
            if (!prepared || off>=bytes || (off&4095)) return false;
            const auto phys=pa+off;
            if (ml_vtophys(uintptr_t(p))!=phys ||
                pmap_cache_attributes(unsigned(phys>>PAGE_SHIFT))!=VM_WIMG_DEFAULT) return false;
            out={phys,true,true,true};
            return true;
        }
        void discard() {
            if (prepared) md->complete();
            if (md) md->release();
            *this={};
        }
    };
    Buffer data{},tables{};
    IOMemoryMap *mapping=nullptr;
    volatile uint32_t *base=nullptr;
    bool prepare() {
        // Require completed Wi-Fi publication and no active or failed
        // gadget owner. The profile excludes any later gadget launch.
        if (PAGE_SIZE!=kTableBytes || !sm8550_apps_smmu_lock || !sm8550_apps_smmu_unlock ||
            __atomic_load_n(&nx_wifi_dma_status,__ATOMIC_ACQUIRE)!=2 ||
            __atomic_load_n(&nx_acm_status[0],__ATOMIC_ACQUIRE)!=0) return false;
        if (!data.allocate(kBytes) || !tables.allocate(kTableBytes)) return false;
        auto *dev=IODeviceMemory::withRange(0x15000000,0xd0000);
        if (!dev) return false;
        mapping=dev->map(kIOMapAnywhere|kIOMapInhibitCache);
        dev->release();
        if (!mapping || mapping->getLength()!=0xd0000) return false;
        const auto va=mapping->getVirtualAddress();
        if (!va || (va&4095) || va>UINTPTR_MAX-0xcffff) return false;
        base=reinterpret_cast<volatile uint32_t *>(va);
        return true;
    }
    Window window() const {
        return {data.ptr,data.bytes,reinterpret_cast<uint64_t *>(tables.ptr),tables.bytes};
    }
    bool page(const void *p,Page &out) { return data.page(p,out) || tables.page(p,out); }
    void discard() {
        if (mapping) mapping->release();
        mapping=nullptr; base=nullptr;
        tables.discard(); data.discard();
    }
    bool lock() { return base && sm8550_apps_smmu_lock(); }
    void releaseLock() { sm8550_apps_smmu_unlock(); }
    void delay() { IODelay(1); }
    bool load(unsigned off,uint32_t &v) { v=base[off/4]; return true; }
    __attribute__((noinline)) bool store(unsigned off,uint32_t value) {
        base[off/4]=value;
        __asm__ volatile ("dsb sy" ::: "memory");
        return true;
    }
    bool cleanTables() {
        for (unsigned i=0;i<kTableBytes;i+=64)
            __asm__ volatile ("dc cvac, %0" :: "r"(tables.ptr+i) : "memory");
        __asm__ volatile ("dsb sy" ::: "memory");
        return true;
    }
};
using HostDma=HostDomain<HostMemory>;
} // namespace nx_usb::dma
#endif
