// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J DWC3 gadget. Prepare an INACTIVE stage-1 table in caller-owned
// RAM. No hardware access, stream installation, allocation or fallback.
#pragma once
#include "NxUsbHandoff.h"
#include <stddef.h>

namespace nx_usb::dma {
// NX729J A17 ssusb@a600000/dwc3@a600000: SID 0x40, dma-coherent,
// qcom,iommu-dma-addr-pool = <0x90000000 0x60000000>. Only the first
// 128 KiB is used. The gadget HAL's dmaPhys() must return the IOVA.
constexpr uint32_t kSid = 0x40, kIova = 0x90000000u;
constexpr unsigned kPage = 4096, kBytes = 0x20000, kTableBytes = 0x4000;
constexpr unsigned kLeaves = kBytes / kPage;
static_assert(!(kIova & 0x1fffff) && kLeaves == 32, "one L3, 32 leaves");

// The NX729J Wire capture. IDR0.ATOSNS means that the optional
// address translation operations are absent. Stage-1 translation still
// exists. Never substitute software for a failed hardware translation.
constexpr bool wireLayout(uint32_t cr, uint32_t id0, uint32_t id1, uint32_t id2) {
    return cr == 0x2c0406 && id0 == 0x4c017e69 && id1 == 0x60000046 && id2 == 0x5111;
}

struct Window {
    uint8_t *data;
    size_t bytes;
    uint64_t *tables;
    size_t tableBytes;
};
struct Function { unsigned ports; bool network; };
struct Grant {
    Report usb;
    uint64_t generation;
    uint32_t sid, asid, idr2;
    bool exclusive, lockHeld, coherent;
};
struct Page {
    uint64_t pa;
    bool pinned, dedicated, wbInnerShareable;
};
struct Config {
    uint64_t generation, dataPa, ttbr0;
    uint32_t sid, iova, bytes, tcr, tcr2, mair, sctlr, cbar, cba2r;
};
enum class Status {
    Ok, BadWindow, NoGrant, NotHalted, Endpoints, Unsupported, BadPage,
    Discontiguous, Alias, Changed, BadConfig, BadTable
};

namespace detail {
// Sm8750Dwc3/Dwc3Gadget.h initDevice() programs both directions up to
// bulk EP 2*n. NCM uses EP 7/8 regardless of the number of ACM ports.
// This checks endpoint numbers only. TX FIFO sizing remains a HAL check.
inline bool endpoints(uint32_t cap, Function f) {
    if (!f.ports || f.ports > 3) return false;
    const unsigned total = (cap >> 12) & 63, in = (cap >> 18) & 31;
    const unsigned need = f.network ? 9 : 2 * f.ports + 1; // includes EP0
    return in >= need && in <= 16 && total >= in + need && total <= in + 16;
}

inline bool halted(const Report &r) {
    const unsigned rev = r.id >> 16;
    return r.state == Halted && r.off == 0xa00 && !r.reset && r.pipe == 7 && r.ref == 3 &&
           (rev == 0x5533 || rev == 0x3331 || rev == 0x3332) &&
           r.hw && !(r.hw & 1) && (r.ctl & 0x3800) == 0x2000 &&
           !(r.dev & (3u << 30)) && r.status != UINT32_MAX && (r.status & (1u << 22));
}

inline bool overlaps(uint64_t a, uint64_t n, uint64_t b, uint64_t m) {
    return a <= b ? b - a < n : a - b < m;
}

template<class Owner>
Status pages(Owner &owner, const void *base, unsigned bytes, uint64_t limit, uint64_t &start) {
    for (unsigned offset = 0; offset < bytes; offset += kPage) {
        Page p{};
        if (!owner.page(static_cast<const uint8_t *>(base) + offset, p) ||
            !p.pinned || !p.dedicated || !p.wbInnerShareable) return Status::BadPage;
        if (!offset) {
            if ((p.pa & (kTableBytes - 1)) || p.pa < 0x80000000 || p.pa > limit - bytes)
                return Status::BadPage;
            if (overlaps(p.pa, bytes, kIova, kBytes)) return Status::Alias;
            start = p.pa;
        } else if (p.pa != start + offset) return Status::Discontiguous;
    }
    return Status::Ok;
}

// Owner holds the Apps SMMU lock and an exclusive, generation-tagged
// lease on a quiescent controller, SID, free context and unused ASID.
// snapshot() supplies a fresh sample (never the latched PE report).
// page() checks each 4K subpage of both pinned 16K-aligned allocations.
// Ownership and CPU cache attributes must remain stable through teardown.
template<class Owner>
Status prepare(Owner &owner, Window w, Function f, Config &c) {
    const uintptr_t data = reinterpret_cast<uintptr_t>(w.data);
    const uintptr_t tables = reinterpret_cast<uintptr_t>(w.tables);
    if (!data || !tables || w.bytes != kBytes || w.tableBytes != kTableBytes ||
        ((data | tables) & (kTableBytes - 1)) || data > UINTPTR_MAX - kBytes ||
        tables > UINTPTR_MAX - kTableBytes || overlaps(data, kBytes, tables, kTableBytes))
        return Status::BadWindow;
    Grant a{};
    if (!owner.snapshot(a) || !a.exclusive || !a.lockHeld || !a.coherent ||
        !a.generation || a.sid != kSid || !a.asid || a.asid > 255) return Status::NoGrant;
    if (!halted(a.usb)) return Status::NotHalted;
    if (!endpoints(a.usb.cap, f)) return Status::Endpoints;
    constexpr unsigned widths[] = {32, 36, 40, 42, 44, 48};
    const unsigned oas = (a.idr2 >> 4) & 15;
    if (!(a.idr2 & (1u << 12)) || oas >= 6 || (a.idr2 & 15) >= 6) return Status::Unsupported;
    const uint64_t limit = uint64_t(1) << widths[oas];
    uint64_t pa = 0, root = 0;
    Status s = pages(owner, w.data, kBytes, limit, pa);
    if (s != Status::Ok) return s;
    s = pages(owner, w.tables, kTableBytes, limit, root);
    if (s != Status::Ok) return s;
    if (overlaps(pa, kBytes, root, kTableBytes)) return Status::Alias;
    Grant b{};
    if (!owner.snapshot(b) || !b.exclusive || !b.lockHeld || !b.coherent ||
        b.generation != a.generation || b.sid != a.sid || b.asid != a.asid ||
        b.idr2 != a.idr2 || !halted(b.usb) || b.usb.id != a.usb.id ||
        b.usb.cap != a.usb.cap || b.usb.hw != a.usb.hw || b.usb.ctl != a.usb.ctl ||
        b.usb.dev != a.usb.dev) return Status::Changed;

    // SM8550 Sm8550QupDma.c (SoC feed 507be685) low 32-bit TTBR0
    // geometry, 4K granule and OAS. EPD1 disables upper address walks.
    c = {a.generation, pa, root | (uint64_t(a.asid) << 48),
         kSid, kIova, kBytes, 0x803020, 0x38000 | oas, 0xff44, 0xc01027, 0x1f300, 1};
    return Status::Ok;
}

// VMSAv8-64 L1 -> L2 -> L3. The rest of the 16K allocation is zero.
// Leaves are PXN+UXN, nG, AF, inner shareable, RW, MAIR[1] = WB/WA.
inline uint64_t descriptor(const Config &c, unsigned index) {
    const uint64_t root = c.ttbr0 & UINT64_C(0x0000fffffffff000);
    if (index == (kIova >> 30)) return (root + kPage) | 3;
    if (index == 512 + ((kIova >> 21) & 511)) return (root + 2 * kPage) | 3;
    if (index >= 1024 && index < 1024 + kLeaves)
        return (c.dataPa + (index - 1024) * kPage) | (UINT64_C(3) << 53) | 0xf47;
    return 0;
}
} // namespace detail

// out must be separate from both allocations. Rejection clears out and
// leaves the caller's table untouched. The caller still has to clean the
// tables to PoC, issue barriers, validate stream/context ownership, sync
// the TLB and verify readback before exposing the IOVA to the gadget.
template<class Owner>
[[nodiscard]] Status build(Owner &owner, Window w, Function f, Config &out) {
    out = {};
    const Status s = detail::prepare(owner, w, f, out);
    if (s != Status::Ok) return s;
    for (unsigned i = 0; i < kTableBytes / sizeof(uint64_t); ++i)
        w.tables[i] = detail::descriptor(out, i);
    return Status::Ok;
}

// Recheck before publication. Audit every entry including unused slots
// and padding without ever following a pointer from untrusted table RAM.
template<class Owner>
[[nodiscard]] Status audit(Owner &owner, Window w, Function f, const Config &c) {
    Config e{};
    const Status s = detail::prepare(owner, w, f, e);
    if (s != Status::Ok) return s;
    if (c.generation != e.generation || c.dataPa != e.dataPa || c.ttbr0 != e.ttbr0 ||
        c.sid != e.sid || c.iova != e.iova || c.bytes != e.bytes ||
        c.tcr != e.tcr || c.tcr2 != e.tcr2 || c.mair != e.mair || c.sctlr != e.sctlr ||
        c.cbar != e.cbar || c.cba2r != e.cba2r) return Status::BadConfig;
    for (unsigned i = 0; i < kTableBytes / sizeof(uint64_t); ++i)
        if (w.tables[i] != detail::descriptor(e, i)) return Status::BadTable;
    return Status::Ok;
}
} // namespace nx_usb::dma
