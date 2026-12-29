// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by WifiProbe.cpp on NX729J. The Apps SMMU is borrowed from
// NativeUfs only while its early callback is on the stack. Never access
// the SMMU's stream registers from the later PCIe or network worker.
extern "C" { uint32_t nx_wifi_dma_diag[15]; }
#include "NxAdspOnline.h"
namespace nx_wcn_dma {
constexpr unsigned bytes = 96u << 20;
struct Memory {
    IOBufferMemoryDescriptor *desc;
    uint8_t *va;
    uint64_t pa;
    bool prepared;
    bool allocate(unsigned length, unsigned alignment) {
        const IOOptionBits options = IOOptionBits(kIODirectionInOut) |
            IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone);
        const unsigned n = length + alignment - PAGE_SIZE;
        desc = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, n, PAGE_SIZE);
        if (!desc || desc->getLength() != n || desc->prepare() != kIOReturnSuccess) return false;
        prepared = true;
        auto *raw = static_cast<uint8_t *>(desc->getBytesNoCopy());
        const uint64_t base = desc->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
        if (!raw || base < 0x80000000 || base > (UINT64_C(1) << 36) - n ||
            ((uintptr_t(raw) | base) & (PAGE_SIZE - 1))) return false;
        const unsigned shift = unsigned(-base & (alignment - 1));
        if (shift > n - length) return false;
        va = raw + shift;
        pa = base + shift;
        // XNU can split one contiguous allocation at a 64 MiB UPL
        // boundary. Verify the actual backing of every CPU page.
        for (unsigned i = 0; i < length; i += PAGE_SIZE) {
            IOByteCount span = 0;
            const uint64_t phys = desc->getPhysicalSegment(shift + i, &span, kIOMemoryMapperNone);
            if (span < PAGE_SIZE || phys != pa + i || ml_vtophys(uintptr_t(va + i)) != phys ||
                pmap_cache_attributes(unsigned(phys >> PAGE_SHIFT)) != VM_WIMG_DEFAULT) return false;
        }
        bzero(va, length);
        return true;
    }
    void discard() {
        if (prepared) desc->complete();
        if (desc) desc->release();
        *this = {};
    }
};
static Memory data, table;
static nx_wifi::DmaLayout layout;
static nx_wifi::Selection selection;
// No addresses or page-table metadata. Immutable after the existing DMA
// status release store. Do not add this to the kernel stack.
static nx_rpc::Capture inherited{};
struct Io {
    volatile uint32_t *base;
    const volatile uint32_t *gcc;
    bool idle() const {
        // Both controllers must remain collapsed until after publication.
        return ((gcc[0x6b008 / 4] >> 15) & 3) == 1 && ((gcc[0x6c004 / 4] >> 15) & 3) == 1;
    }
    bool read(unsigned off, uint32_t &value) {
        if ((off & 3) || off >= 0xd0000) return false;
        value = base[off / 4];
        return true;
    }
    // Keep one variable-value store for trapped Qualcomm SMMU MMIO,
    // including zero writes to the context TLB maintenance registers.
    __attribute__((noinline)) bool write(unsigned off, uint32_t value) {
        if (off < 0x800 || (off & 3) || off >= 0xd0000 || !idle()) return false;
        base[off / 4] = value;
        __asm__ volatile ("dsb sy" ::: "memory");
        return true;
    }
    bool clean() {
        for (unsigned off = 0; off < PAGE_SIZE; off += 64)
            __asm__ volatile ("dc cvac, %0" :: "r"(table.va + off) : "memory");
        __asm__ volatile ("dsb sy" ::: "memory");
        return true;
    }
    void delay() { IODelay(1); }
};
static bool requested() {
    unsigned value = 0;
    return PE_parse_boot_argn("nx-dma", &value, sizeof value) && value == 1;
}
static int prepare(uintptr_t base, bool &retain) {
    if (!base || (base & 4095) || PAGE_SIZE != 16384 || !sm8550_apps_smmu_lock ||
        !sm8550_apps_smmu_unlock) return -21;
    unsigned v = 0;
    if (!PE_parse_boot_argn("wifi", &v, sizeof v) || v != 5 ||
        !PE_parse_boot_argn("nx-wcn-power", &v, sizeof v) || v != 1 ||
        !PE_parse_boot_argn("native-ufs-coherent", &v, sizeof v) || v ||
        !PE_parse_boot_argn("sheng-video", &v, sizeof v) || v) return -22;
    if (nx_online::selected()) {
        if (!nx_online::allowed()) return -22;
    } else if (PE_parse_boot_argn("adsp", &v, sizeof v) && v) return -22;
    const char *const exclude[] = {"usb", "nx-acm", "nx-kiwi", "bluetooth",
                                   "dpu-scanout", "platform-sleep", "cam", "cpufreq"};
    for (const auto key : exclude) if (PE_parse_boot_argn(key, &v, sizeof v) && v) return -22;
    if (!data.allocate(bytes, nx_wifi::dmaBlock)) return -23;
    if (!table.allocate(PAGE_SIZE, PAGE_SIZE)) return -24;
    layout = {table.pa, data.pa, bytes};
    auto *words = reinterpret_cast<uint64_t *>(table.va);
    if (!layout.build(words)) return -25;
    Window gcc{};
    if (!mapWindow(gcc, kGcc, nx_wcn::gccBytes, kIOMapInhibitCache | kIOMapReadOnly)) return -26;
    int rc = -27;
    {
        AppsSmmuLock guard;
        if (guard.ready()) {
            Io io{reinterpret_cast<volatile uint32_t *>(base), gcc.va};
            nx_wifi::Report report{};
            report.rpc=&inherited;
            rc = nx_wifi::attach(io, layout, words, selection, retain, &report);
            // One writer. The release store to nx_wifi_dma_status publishes
            // the final snapshot even on failure. No subsequent MMIO needed.
            const uint32_t values[] = {report.control, report.id0, report.id1, report.id2,
                selection.slot, selection.bank, selection.asid, selection.vmid,
                report.fail, report.diff, report.skip, report.initialCtl, report.liveCtl, report.fsr,
                report.tcr2};
            static_assert(sizeof values == sizeof nx_wifi_dma_diag);
            for (unsigned i = 0; i < sizeof values / sizeof *values; ++i) nx_wifi_dma_diag[i] = values[i];
        }
    }
    release(gcc);
    return rc;
}
static bool ready() {
    return __atomic_load_n(&nx_wifi_dma_status, __ATOMIC_ACQUIRE) == 2 &&
           data.va && table.va && layout.bufferPa == data.pa && layout.tablesPa == table.pa &&
           layout.bytes == bytes && layout.verify(reinterpret_cast<volatile uint64_t *>(table.va));
}
} // namespace nx_wcn_dma

extern "C" void nx729j_wifi_smmu(uintptr_t base) {
    if (!nx_wcn_dma::requested()) return;
    int32_t expected = 0;
    if (!__atomic_compare_exchange_n(&nx_wifi_dma_status, &expected, 1, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    bool retain = false;
    const int result = nx_wcn_dma::prepare(base, retain);
    if (!retain) {
        nx_wcn_dma::table.discard();
        nx_wcn_dma::data.discard();
    }
    __atomic_store_n(&nx_wifi_dma_status, result, __ATOMIC_RELEASE);
}

extern "C" int nx_rpc_text(char *text, size_t size) {
    if (!text || !size) return -EINVAL;
    text[0]=0;
    // An incomplete handoff is never a valid absence of inherited routes.
    if (__atomic_load_n(&nx_wifi_dma_status, __ATOMIC_ACQUIRE)!=2) return -ENOENT;
    nx_rpc::Snapshot s{};
    const int n=nx_wcn_dma::inherited.describe(s) ?
        snprintf(text,size,"rpc=early passes=4 active=%04x inactive=%04x bypass=%04x fault=%04x "
                 "multiple=%04x staged=%04x wide=%04x peer=%04x same_cb=%02x partial=%u applied=0",
                 s.active,s.inactive,s.bypass,s.fault,s.multiple,s.staged,s.wide,s.peer,s.sameBank,
                 unsigned(s.partial)) :
        snprintf(text,size,"rpc=uncertain applied=0");
    if (n<=0 || size_t(n)>=size) { text[0]=0; return -EOVERFLOW; }
    return n;
}
