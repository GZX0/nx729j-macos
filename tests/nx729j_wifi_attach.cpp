// SPDX-License-Identifier: BSD-2-Clause-Patent
// IOKit stand-in for the early Wi-Fi callback. All device memory is synthetic.
#include "NxWifiStream.h"
#include "NxWcnSnapshot.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
using IOOptionBits = unsigned;
using IOByteCount = size_t;
enum { kIODirectionInOut=3, kIOMemoryPhysicallyContiguous=4, kIOMemoryMapperNone=8,
       kIOReturnSuccess=0, kIOMapInhibitCache=16, kIOMapReadOnly=32, VM_WIMG_DEFAULT=0,
       PAGE_SIZE=16384, PAGE_SHIFT=14, kGcc=1 };
static void *kernel_task;
static volatile int32_t nx_wifi_dma_status;
namespace {
alignas(4096) uint32_t regs[0xd0000/4], clocks[nx_wcn::gccBytes/4];
// Windows object files cannot request native 16 KiB alignment.
uint8_t backing[(98u<<20) + 2*PAGE_SIZE];
uint8_t *const pool = backing + (-uintptr_t(backing) & (PAGE_SIZE - 1));
uint8_t *const pages = pool + (98u<<20);
constexpr uint64_t base = 0x180004000, root = 0x101004000;
unsigned allocated, prepared, completed, freed, cleaned, barriers;
bool locked;
enum Fault { normal, disabled, other, noData, noTable, noPrepare, split, alias, cache, busy, noLock, badID };
Fault fault;
bool parse(const char *key, unsigned *out, size_t n) {
    assert(n == sizeof(*out));
    if (!strcmp(key, "nx-dma")) *out = fault != disabled;
    else if (!strcmp(key, "wifi")) *out = 5;
    else if (!strcmp(key, "nx-wcn-power")) *out = 1;
    else if (!strcmp(key, "native-ufs-coherent") || !strcmp(key, "sheng-video")) *out = 0;
    else if (!strcmp(key, "usb")) *out = fault == other;
    else return false;
    return true;
}
void barrier() { assert(locked); ++barriers; }
void cache_line(uint8_t *p) { assert(locked && p == pages + 64 * cleaned); ++cleaned; }
void IODelay(unsigned) { assert(false); }
void zero_range(void *p, size_t length) { memset(p, 0, length); }
uint64_t ml_vtophys(uintptr_t va) {
    const auto offset = va - uintptr_t(pool);
    if (offset < (98u<<20)) return base + offset + (fault == alias && offset == (80u<<20) ? 1 : 0);
    assert(va == uintptr_t(pages));
    return root;
}
unsigned pmap_cache_attributes(unsigned page) {
    return fault == cache && page == (root >> PAGE_SHIFT) ? 1 : VM_WIMG_DEFAULT;
}
struct Window { volatile uint32_t *va; };
bool mapWindow(Window &w, unsigned addr, unsigned len, unsigned options) {
    assert(addr == kGcc && len == sizeof clocks && options == (kIOMapInhibitCache|kIOMapReadOnly));
    w.va = clocks;
    return true;
}
void release(Window &w) { assert(!locked && w.va == clocks); w.va = nullptr; }
auto sm8550_apps_smmu_lock = +[] { assert(!locked); return locked = (fault != noLock); };
auto sm8550_apps_smmu_unlock = +[] { assert(locked); locked = false; };
struct AppsSmmuLock {
    AppsSmmuLock() { sm8550_apps_smmu_lock(); }
    bool ready() { return locked; }
    ~AppsSmmuLock() { if (locked) sm8550_apps_smmu_unlock(); }
};
} // namespace
struct IOBufferMemoryDescriptor {
    unsigned n;
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *, unsigned options, unsigned len, unsigned align) {
        static IOBufferMemoryDescriptor desc[2];
        assert(options == 15 && align == PAGE_SIZE && !locked && allocated < 2);
        assert(len == (allocated ? PAGE_SIZE : (98u<<20) - PAGE_SIZE));
        if ((!allocated && fault == noData) || (allocated && fault == noTable)) return nullptr;
        desc[allocated].n = len;
        return &desc[allocated++];
    }
    unsigned getLength() { return n; }
    int prepare() { if (fault == noPrepare) return -1; ++prepared; return 0; }
    void complete() { assert(prepared > completed); ++completed; }
    void release() { assert(allocated > freed); ++freed; }
    void *getBytesNoCopy() { return n == PAGE_SIZE ? pages : pool; }
    uint64_t getPhysicalSegment(unsigned off, IOByteCount *span, unsigned mapper) {
        assert(off < n && mapper == kIOMemoryMapperNone);
        if (span) *span = PAGE_SIZE;
        if (n == PAGE_SIZE) return root;
        return base + off + (fault == split && off >= (64u<<20) ? PAGE_SIZE : 0);
    }
};
// This fixture exercises the standalone Wi-Fi profile, never online ADSP.
static bool PE_parse_boot_arg_str(const char *, char *, size_t) { assert(false); return false; }
#define PE_parse_boot_argn parse
#define bzero zero_range
#include "NxWifiAttach.inc"

static void check(Fault f, int status) {
    assert(!locked);
    allocated = prepared = completed = freed = cleaned = barriers = 0;
    fault = f;
    nx_wifi_dma_status = 0;
    nx_wcn_dma::inherited={};
    char rpc[256]="old";
    assert(nx_rpc_text(rpc,sizeof rpc)==-ENOENT && !rpc[0]);
    memset(regs, 0, sizeof regs);
    regs[0] = 0x2e0406;
    regs[0x20/4] = 0x4c017e69;
    regs[0x24/4] = 0x60000046;
    regs[0x28/4] = fault == badID ? 0x5112 : 0x5111;
    regs[0x808/4] = 0x80000060;
    regs[0xc08/4] = 68;
    regs[0x80c/4] = 0x80801003;
    regs[0xc0c/4] = 68;
    regs[0x810/4] = 0x80001063;
    regs[0xc10/4] = 0x20000;
    for (unsigned i = 1; i < 61; ++i) {
        if (i == 2) continue;
        regs[(0x80000 + i*4096)/4] = 0x1006;
        regs[(0x80058 + i*4096)/4] = 0x400;
    }
    clocks[0x6b008/4] = (fault == busy ? 2 : 1) << 15;
    clocks[0x6c004/4] = 1 << 15;
    nx729j_wifi_smmu(uintptr_t(regs));
    assert(nx_wifi_dma_status == status && !locked);
    if (f == badID || f == normal) {
        assert(nx_wifi_dma_diag[0] == regs[0] && nx_wifi_dma_diag[1] == regs[0x20/4]);
        assert(nx_wifi_dma_diag[2] == regs[0x24/4] && nx_wifi_dma_diag[3] == regs[0x28/4]);
        assert(nx_wifi_dma_diag[5] == (status == 2 ? 1u : 0u));
    }
    assert(regs[0x808/4] == 0x80000060 && regs[0xc08/4] == 68);
    if (status == 2) {
        const int n=nx_rpc_text(rpc,sizeof rpc);
        assert(n>0 && !strcmp(rpc,"rpc=early passes=4 active=0000 inactive=0003 bypass=0000 fault=0004 "
               "multiple=0000 staged=0000 wide=0000 peer=0003 same_cb=00 partial=0 applied=0"));
        assert(nx_rpc_text(rpc,n)==-EOVERFLOW && !rpc[0]);
        memset(regs+0x80c/4,0,8); // No new MMIO when reading the cached result.
        assert(nx_rpc_text(rpc,n+1)==n && strstr(rpc,"inactive=0003"));
        assert(nx_wifi_dma_diag[11] == 0x1006 && nx_wifi_dma_diag[12] == 0xc01027 &&
               nx_wifi_dma_diag[13] == 0x400 && nx_wifi_dma_diag[14] == 0x38001);
        assert(nx_wcn_dma::ready() && allocated == 2 && !freed && !completed);
        assert(regs[0x800/4] == 0x80001401 && cleaned == PAGE_SIZE/64 && barriers > 1);
        assert(nx_wcn_dma::data.pa == 0x180200000 && nx_wcn_dma::table.pa == root);
        pages[0] ^= 1;
        assert(!nx_wcn_dma::ready());
    } else {
        assert(nx_rpc_text(rpc,sizeof rpc)==-ENOENT && !rpc[0]);
        assert(!nx_wcn_dma::ready() && !regs[0x800/4] && !barriers && !cleaned);
        assert(allocated == freed && prepared == completed);
    }
    const unsigned prior = allocated;
    nx729j_wifi_smmu(uintptr_t(regs));
    assert(nx_wifi_dma_status == status && allocated == prior);
}
int main() {
    check(disabled, 0);
    check(other, -22);
    check(noData, -23);
    check(noPrepare, -23);
    check(split, -23);
    check(alias, -23);
    check(noTable, -24);
    check(cache, -24);
    check(busy, -11);
    check(noLock, -27);
    check(badID, -3);
    check(normal, 2);
}
