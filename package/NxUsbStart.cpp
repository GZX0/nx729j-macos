// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built into the NX729J macOS kernel only. UFS borrows no USB memory.
// The legacy profile finishes its SMMU work in the synchronous handoff.
// The online route below uses the separate, retained board worker domain.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <vm/memory_types.h>
#include <pexpert/pexpert.h>
#include "AppsSmmuLock.h"
#include "NxUsbPort.h"
#include "NxUsbBus.h"
#include "NxUsbWorker.h"
#include "NxAcmPeripheral.h"
#include "NxNcmWorker.h"

extern "C" unsigned int pmap_cache_attributes(unsigned int);
extern "C" vm_offset_t ml_vtophys(vm_offset_t);
// Implemented by WifiProbe.cpp.  The preflight wrapper calls the existing
// read-only DWC3 handoff sampler with wire=false, so it never maps SMMU or
// SuperSpeed glue registers and never emits a controller write.
extern void nxObserveUsb(bool wire);
// No PAs, serial data, account names or host identifiers in the report.
extern "C" { volatile int32_t nx_acm_status[7]; }
extern "C" volatile int32_t nx_typec[7];

namespace nx_usb {
namespace {
void mark(unsigned field, int value) {
    __atomic_store_n(&nx_acm_status[field], value, __ATOMIC_RELEASE);
}
bool requested() {
    return acmProfile([](const char *key, unsigned &n) {
        return PE_parse_boot_argn(key, &n, sizeof n);
    });
}
struct Memory {
    IOBufferMemoryDescriptor *memory = nullptr;
    uint8_t *bytes = nullptr;
    uint64_t physical = 0;
    unsigned size = 0;
    bool allocate(unsigned n) {
        const IOOptionBits options = IOOptionBits(kIODirectionInOut) |
            IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone);
        memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, n, dma::kTableBytes);
        if (!memory || memory->getLength() != n || memory->prepare() != kIOReturnSuccess) return false;
        bytes = static_cast<uint8_t *>(memory->getBytesNoCopy());
        IOByteCount span = 0;
        physical = memory->getPhysicalSegment(0, &span, kIOMemoryMapperNone);
        if (!bytes || span < n || physical < 0x80000000 || physical > (uint64_t(1)<<36) - n ||
            ((uintptr_t(bytes) | physical) & 0x3fff)) return false;
        size = n;
        bzero(bytes, n);
        return true;
    }
    bool page(const void *p, dma::Page &out) {
        const uintptr_t offset = uintptr_t(p) - uintptr_t(bytes);
        if (!size || offset >= size || (offset & 4095)) return false;
        IOByteCount span = 0;
        const auto pa = memory->getPhysicalSegment(offset, &span, kIOMemoryMapperNone);
        if (pa != physical + offset || span < 4096 || ml_vtophys(uintptr_t(p)) != pa ||
            pmap_cache_attributes(unsigned(pa >> PAGE_SHIFT)) != VM_WIMG_DEFAULT) return false;
        out = {pa, true, true, true};
        return true;
    }
};

class Platform final {
    Memory data{}, tables{};
    volatile uint32_t *base = nullptr;
    bool leased = false, holding = false;
public:
    Port port{};
    bool prepare(uintptr_t va) {
        if (!va || (va & 4095) || PAGE_SIZE != dma::kTableBytes ||
            !sm8550_apps_smmu_lock || !sm8550_apps_smmu_unlock) return false;
        base = reinterpret_cast<volatile uint32_t *>(va);
        if (!port.prepare()) return false;
        mark(0, -3);
        // The profile excludes nx-rails. Publish the first Type-C
        // sample, including errors, without repeating the transaction.
        Sense sense{};
        const Vbus initial = port.physicalVbus(&sense);
        const uint32_t words[] = {sense.model, sense.kind, sense.owner, sense.sink, sense.sm, sense.misc};
        for (unsigned i = 0; i < 6; ++i)
            __atomic_store_n(&nx_typec[i + 1], int32_t(words[i]), __ATOMIC_RELAXED);
        __atomic_store_n(&nx_typec[0], sense.state, __ATOMIC_RELEASE);
        mark(4, int(initial));
        if (initial != Vbus::Present || !port.dualPeripheralReady()) return false;
        mark(0, -4);
        return data.allocate(dma::kBytes) && tables.allocate(dma::kTableBytes);
    }
    dma::Window window() {
        return {data.bytes, data.size, reinterpret_cast<uint64_t *>(tables.bytes), tables.size};
    }
    bool claim(const dma::Window &w) {
        if (leased || !base || !port.healthy() || !requested() ||
            w.data != data.bytes || w.bytes != dma::kBytes || w.bytes != data.size ||
            w.tables != window().tables || w.tableBytes != dma::kTableBytes ||
            w.tableBytes != tables.size || port.physicalVbus() != Vbus::Present) return false;
        leased = true;
        return true;
    }
    bool lock() {
        if (!base || !leased || holding || !sm8550_apps_smmu_lock()) return false;
        holding = true;
        return true;
    }
    void unlock() {
        holding = false;
        sm8550_apps_smmu_unlock();
    }
    void dropMapping() { base = nullptr; }
    bool healthy() const { return leased && port.healthy(); }
    // This is the same platform trust boundary as Sm8550QupDma.c: the
    // stock boot chain has handed off its NS clients and does not leave
    // implementation-specific locked TLB entries. No software read of
    // IDR0 or a zero SCTLR could establish that by itself. The manual
    // profile excludes other S1 writers for this boot. Require an empty
    // S1 survey, a newly selected ASID and successful TLBIALL + SYNC.
    bool exclusive() const { return base && holding && healthy(); }
    // NX729J A17 marks both apps-smmu and dwc3 dma-coherent. The CPU
    // alias of every page must additionally have default WB attributes.
    bool coherent() const { return exclusive() && PAGE_SIZE == dma::kTableBytes; }
    bool page(const void *p, dma::Page &out) {
        return exclusive() && (data.page(p, out) || tables.page(p, out));
    }
    uint64_t root() const { return tables.physical; }
    bool clean(void *p, unsigned length) {
        if (!exclusive() || p != tables.bytes || length != dma::kTableBytes) return false;
        for (unsigned off = 0; off < length; off += 64)
            __asm__ volatile ("dc cvac, %0" :: "r"(tables.bytes + off) : "memory");
        port.barrier();
        return true;
    }
    bool readWord(unsigned off, uint32_t &word) {
        if (!exclusive()) return false;
        word = base[off / 4];
        return true;
    }
    bool writeWord(unsigned off, uint32_t value) {
        if (!exclusive()) return false;
        base[off / 4] = value;
        port.barrier();
        return true;
    }
    void report(const dma::Selection &s, const dma::Isolation &i) {
        mark(1, s.state); mark(2, i.state); mark(3, i.enabled);
    }
};

using Bus = EarlyBus<Platform>;
struct Controller final {
    Platform hw{};
    Bus bus{hw};
    Owner<Bus> owner{bus};
    Worker<Bus> worker{owner,501};
    static void *operator new(size_t, void *where) noexcept { return where; }
    void record() {
        mark(5, int(owner.mapping())); mark(6, int(owner.phase()));
    }
    static void poll(void *ctx, wait_result_t) {
        auto &c = *static_cast<Controller *>(ctx);
        thread_set_thread_name(current_thread(), "nx_acm");
        mark(0, 2);
        const int result = c.worker.run();
        c.record();
        mark(0, -100 - result);
        thread_terminate(current_thread());
    }
    void start(uintptr_t va) {
        mark(0, -2);
        if (!hw.prepare(va)) { bus.seal(); return; }
        mark(0, -5);
        const bool online = owner.start(hw.window(), Startup::WireDual);
        bus.seal();
        record();
        if (online) {
            thread_t thread = nullptr;
            if (kernel_thread_start(poll, this, &thread) == KERN_SUCCESS) {
                thread_deallocate(thread);
                return;
            }
            mark(0, -6);
        }
        if (owner.phase() == Phase::Online || owner.phase() == Phase::Retained) owner.halt();
        record();
    }
};
} // namespace
} // namespace nx_usb

namespace nx_usb::pc {
// No thread creation or UFS pointer here. The board worker remains the
// sole owner while the node is published. Both the endpoint and its
// disabled node callbacks must outlive this stack frame.
struct OnlineController final {
    using Device=Peripheral<nx_usb::Port>;
    Device device{};
    Worker<void,Device> worker{device,501};
    static void *operator new(size_t,void *where) noexcept {return where;}
};
extern "C" bool nx_pc_network_ready() {
    if (!ncm::nx_ncm_available()) return false;
    auto user=consoleUser(501);
    const bool allowed=user.current();
    user.release();
    return allowed;
}
extern "C" bool nx_pc_run(const Backend *ops,Activity *out) {
    static unsigned claimed;
    if (!out || !ops || !ops->valid() ||
        __atomic_load_n(&nx_acm_status[0],__ATOMIC_ACQUIRE) ||
        __atomic_exchange_n(&claimed,1u,__ATOMIC_ACQ_REL)) return false;
    // A single board reservation covers both wire personalities. No
    // character node or additional SMMU mapping for Ethernet.
    if (ops->network) {
        using Net=NetworkWorker<nx_usb::Port>;
        alignas(Net) static uint8_t networkStorage[sizeof(Net)];
        return (new(networkStorage) Net{})->run(*ops,*out);
    }
    alignas(OnlineController) static uint8_t onlineStorage[sizeof(OnlineController)];
    auto &c=*(new(onlineStorage) OnlineController{});
    const bool started=c.device.start(*ops);
    int rc=0;
    if (started) rc=c.worker.run(OnlineController::Device::registered,&c.device);
    else if (c.device.phase()==Phase::Retained || c.device.phase()==Phase::Online)
        c.device.halt();
    *out=c.device.activity();
    if (rc && out->error==None) out->error=Node;
    return started && out->stage==Restored && out->halted;
}
} // namespace nx_usb::pc

extern "C" void nx729j_begin_acm(uintptr_t base) {
    using namespace nx_usb;
    static unsigned attempted;
    unsigned mode = 0;
    if (!PE_parse_boot_argn("nx-acm", &mode, sizeof mode) || mode != 1 ||
        __atomic_exchange_n(&attempted, 1u, __ATOMIC_ACQ_REL)) return;
    mark(0, -1);
    if (!requested()) return;
    // No dynamic initializer, worker stack allocation or reclaim on DMA
    // failure. This includes the two 32 KiB character device buffers.
    alignas(Controller) static uint8_t storage[sizeof(Controller)];
    (new (storage) Controller{})->start(base);
}

extern "C" void nx729j_usb_readonly_preflight(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("nx-acm-preflight", &mode, sizeof mode) || mode != 1)
        return;
    if (!nx_usb::usbPreflightProfile([](const char *key, unsigned &n) {
            return PE_parse_boot_argn(key, &n, sizeof n);
        })) return;
    // This uses only NxUsbHandoff::sample through nxObserveUsb(false).  The
    // Linux v6.18 minimal DTS selects high-speed peripheral mode, so no
    // SuperSpeed pair transition, Apps-SMMU lease, or DCTL RUN_STOP write is
    // appropriate for this first hardware check.
    nxObserveUsb(false);
}
