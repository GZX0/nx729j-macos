// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J: publish a single USB DMA stream only after an independent
// translation check. Based on the SM8550 QUP attach order (507be685)
// and arm-smmu.c (Linux v6.18.66). No MMIO implementation or boot hook.
#pragma once
#include "NxUsbDma.h"

namespace nx_usb::dma {
// The board owner must reserve a free slot, stage-1 bank and fresh ASID
// under the Apps SMMU lock. Do not infer ownership merely from zeroes.
// All offsets are relative to the 0xd0000-byte Apps SMMU, 4K layout.
// locked() covers the generation, allocations, controller halt, context,
// ASID and SID exclusion. Stores include a publication barrier. Word
// pairs ATS1PR and PAR are single 64-bit transactions. Any incomplete
// operation after publication starts retains everything until reboot.
struct Reservation { unsigned slot, bank; };
enum class StreamState { Fresh, Rejected, Retained, Mapped };

namespace detail {
// Independent of descriptor() and its indices. Decode a *read-back* root,
// then intersect each entry's VA interval with the allowed span. Never
// dereference a PA from the hardware or a descriptor. The only tables the
// checker can visit are the three fixed pages in the pinned 16K allocation.
// This proves the software layout, not the hardware's translation or snoop.
template<class Owner>
bool walkWireTables(Owner &io, Window w, const Config &plan, uint64_t ttbr) {
    static_assert(kIova == 0x90000000 && kBytes == 32 * 4096 && kTableBytes == 4 * 4096,
                  "Wire is restricted to one fixed 128 KiB USB aperture");
    constexpr uint64_t limit = UINT64_C(1) << 36;
    constexpr uint64_t end = uint64_t(kIova) + kBytes;
    constexpr uint64_t address = (limit - 1) & ~UINT64_C(4095);
    constexpr uint64_t leaf = (UINT64_C(3) << 53) | (1u << 11) | (1u << 10) |
                              (3u << 8) | (1u << 6) | (1u << 2) | 3; // XN, nG, AF, IS, RW, MAIR[1]
    const uint64_t root = ttbr & address, asid = ttbr >> 48;
    const auto data = reinterpret_cast<uintptr_t>(w.data), tables = reinterpret_cast<uintptr_t>(w.tables);
    if (!w.data || !w.tables || w.bytes != kBytes || w.tableBytes != kTableBytes ||
        ((data | tables) & 0x3fff) || data > UINTPTR_MAX - kBytes || tables > UINTPTR_MAX - kTableBytes ||
        overlaps(data, kBytes, tables, kTableBytes) ||
        !asid || asid > 255 || ttbr != plan.ttbr0 || ttbr != (root | (asid << 48)) ||
        plan.iova != kIova || plan.bytes != kBytes || plan.sid != kSid ||
        ((root | plan.dataPa) & 0x3fff) || root < 0x80000000 || root > limit - kTableBytes ||
        plan.dataPa < 0x80000000 || plan.dataPa > limit - kBytes ||
        overlaps(root, kTableBytes, plan.dataPa, kBytes) || overlaps(root, kTableBytes, kIova, kBytes) ||
        overlaps(plan.dataPa, kBytes, kIova, kBytes)) return false;

    // Check each CPU subpage against the PA it must occupy, including
    // unused padding. Owner keeps both allocations pinned under the lock.
    auto pinned = [&](const uint8_t *va, uint64_t pa) {
        Page p{};
        return io.page(va, p) && p.pinned && p.dedicated && p.wbInnerShareable && p.pa == pa;
    };
    for (unsigned off = 0; off < kBytes; off += 4096)
        if (!pinned(w.data + off, plan.dataPa + off)) return false;
    for (unsigned off = 0; off < kTableBytes; off += 4096)
        if (!pinned(reinterpret_cast<const uint8_t *>(w.tables) + off, root + off)) return false;

    const volatile uint64_t *const words = w.tables;
    uint64_t base = 0;
    unsigned pages = 0;
    for (unsigned level = 0; level < 3; ++level) {
        const uint64_t span = UINT64_C(1) << (30 - 9 * level);
        for (unsigned index = 0; index < 512; ++index) {
            const uint64_t va = base + index * span;
            const uint64_t d = words[level * 512 + index];
            if (va >= end || va + span <= kIova) {
                if (d) return false; // holes, adjacent guards, unused root slots
            } else if (level != 2) {
                if ((d & ~address) != 3 || (d & address) != root + (level + 1) * 4096) return false;
            } else {
                if ((d & ~address) != leaf || (d & address) != plan.dataPa + (va - kIova)) return false;
                ++pages;
            }
        }
        base = kIova & ~(span - 1);
    }
    for (unsigned i = 1536; i < 2048; ++i)
        if (words[i]) return false;
    return pages == 32;
}
} // namespace detail

template<class Owner>
class Stream {
    Owner &io;
    StreamState phase = StreamState::Fresh;
    Reservation where{};
    uint32_t cb = 0;
    uint64_t generation = 0;
    uint32_t cr = 0, id0 = 0, id1 = 0, id2 = 0;
    bool wire = false;
    // A competing mapping may have valid descriptors and still not be
    // the mapping this stream published. Keep the original ASID + PA pair
    // and virtual aliases; sizes, SID and IOVA are fixed by walkWireTables.
    const uint8_t *mappedData = nullptr;
    const uint64_t *mappedTables = nullptr;
    uint64_t mappedPa = 0, mappedTtbr = 0;

    bool owned() { return io.locked(generation, where); }
    bool get(uint32_t reg, uint32_t &v) {
        return owned() && io.load32(reg, v);
    }
    bool same(uint32_t reg, uint32_t v) {
        uint32_t word;
        return get(reg, word) && word == v;
    }
    bool put(uint32_t reg, uint32_t value) {
        return owned() && io.store32(reg, value) && same(reg, value);
    }
    bool wait(uint32_t reg) {
        for (unsigned i = 0; i < 1000; ++i) {
            uint32_t word;
            if (!get(reg, word)) return false;
            if (!(word & 1)) return true;
            io.delayUs(1);
        }
        return false;
    }
    uint32_t match() const { return 0x800 + where.slot * 4; }
    uint32_t route() const { return 0xc00 + where.slot * 4; }

    bool geometry(const Config &plan, bool allowWireWalk) {
        if (!get(0, cr) || !get(0x20, id0) || !get(0x24, id1) || !get(0x28, id2)) return false;
        // IHI 0062D.c 4.1.1: with ATOSNS set the CB translation
        // registers are RAZ/WI. Never try them, even as a probe.
        wire = allowWireWalk && wireLayout(cr, id0, id1, id2);
        if ((cr & 0x409) != 0x400 || (!wire && (id0 & 0x4c000100) != 0x48000000) ||
            (id1 >> 31) || !(id2 & 0x1000) || ((id2 >> 4) & 15) != (plan.tcr2 & 15)) return false;
        if (wire) {
            Grant grant{};
            if (!io.snapshot(grant) || grant.idr2 != id2 || grant.generation != generation ||
                grant.asid != (plan.ttbr0 >> 48) || grant.sid != kSid || !grant.exclusive ||
                !grant.lockHeld || !grant.coherent || !detail::halted(grant.usb)) return false;
        }
        const unsigned slots = id0 & 255, banks = id1 & 255, s2 = (id1 >> 16) & 255;
        const unsigned pages = 1u << (((id1 >> 28) & 7) + 1);
        // Never use bank zero, a stage-2-only bank or the reserved last bank.
        if (slots > 128 || where.slot >= slots || banks > 128 || banks < 3 ||
            !where.bank || where.bank < s2 || where.bank >= banks - 1 ||
            pages < 2 || (pages + banks) * 4096 > 0xd0000) return false;
        cb = (pages + where.bank) * 4096;
        return true;
    }
    bool stable() {
        return same(0, cr) && same(0x20, id0) && same(0x24, id1) && same(0x28, id2);
    }
    enum class Route { Empty, Staged, Published };
    bool exclusive(Route current) {
        for (unsigned i = 0; i < (id0 & 255); ++i) {
            uint32_t smr, s2cr;
            if (!get(0x800 + i * 4, smr)) return false;
            if (i == where.slot) {
                if (!get(route(), s2cr)) return false;
                if (current == Route::Empty) {
                    if (smr || (s2cr && s2cr != (2u << 16))) return false;
                } else if (s2cr != where.bank ||
                           smr != (current == Route::Published ? 0x80000000u | kSid : 0)) return false;
                continue;
            }
            if (!(smr & 0x80000000u)) continue;
            if (!((smr ^ kSid) & 0x7fffu & ~(smr >> 16)) || !get(0xc00 + i * 4, s2cr) ||
                (!(s2cr & 0x30000) && (s2cr & 255) == where.bank)) return false;
        }
        return true;
    }
    bool unused() {
        return stable() && exclusive(Route::Empty) &&
               same(0x1000 + 4 * where.bank, 0) && same(0x1800 + 4 * where.bank, 0) &&
               same(cb, 0) && same(cb + 0x58, 0) && (wire || same(cb + 0x8f0, 0)) && same(cb + 0x7f4, 0);
    }
    bool wireCheck(Window area, const Config &plan, Route current) {
        uint32_t lo, hi;
        // Read back the complete live 32-bit VA / 36-bit PA configuration
        // after enabling S1, including the disabled upper translation base.
        return stable() && exclusive(current) && same(cb + 0x58, 0) && same(cb + 0x7f4, 0) &&
               same(0x1800 + 4 * where.bank, 1) && same(0x1000 + 4 * where.bank, 0x1f300) &&
               same(cb, 0xc01027) && same(cb + 0x10, 0x38001) && same(cb + 0x30, 0x803020) &&
               same(cb + 0x28, 0) && same(cb + 0x2c, 0) && same(cb + 0x38, 0xff44) &&
               same(cb + 0x3c, 0) && get(cb + 0x20, lo) && get(cb + 0x24, hi) &&
               detail::walkWireTables(io, area, plan, (uint64_t(hi) << 32) | lo) &&
               same(cb + 0x58, 0) && owned();
    }
    bool invalidate(const Config &plan) {
        // Wire follows SM8550 QUP's CB_TLBIALL to include stale global
        // translations. The owner guarantees no locked entries or
        // concurrent global aliases in the shared VMID. Keep the ATOS
        // path's fresh-ASID invalidation. Neither touches global controls.
        return owned() && (wire ? io.store32(cb + 0x618, 0) :
                           io.store32(cb + 0x610, uint32_t(plan.ttbr0 >> 48))) &&
               owned() && io.store32(cb + 0x7f0, 0) && wait(cb + 0x7f4) && same(cb + 0x58, 0);
    }

    bool checkPages(const Config &plan) {
        constexpr uint64_t address = UINT64_C(0x0000fffffffff000);
        for (unsigned i = 0; i < kLeaves; ++i) {
            const uint64_t off = i * kPage;
            uint64_t par;
            if (!owned() || !io.store64(cb + 0x800, plan.iova + off) ||
                !wait(cb + 0x8f0) || !owned() || !io.load64(cb + 0x50, par) ||
                (par & 1) || (par & address) != plan.dataPa + off || !same(cb + 0x58, 0)) return false;
        }
        return true;
    }
public:
    explicit Stream(Owner &o) : io(o) {}
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;
    StreamState state() const { return phase; }

    // Transfer between quiescent owners of this same controller, e.g.
    // before starting the host and again after HCHalted. Caller holds the
    // Apps SMMU lock. Never infer a mapping from a table walk alone or
    // reuse an old lease after an ASID/bank change. No SMMU writes here.
    [[nodiscard]] bool verifyMapped(Owner &owner, Reservation slot, Window area, const Config &plan) {
        return &owner == &io && phase == StreamState::Mapped && wire &&
               generation && generation == plan.generation &&
               slot.slot == where.slot && slot.bank == where.bank &&
               area.data == mappedData && area.tables == mappedTables &&
               plan.dataPa == mappedPa && plan.ttbr0 == mappedTtbr &&
               plan.tcr == 0x803020 && plan.tcr2 == 0x38001 && plan.mair == 0xff44 &&
               plan.sctlr == 0xc01027 && plan.cbar == 0x1f300 && plan.cba2r == 1 &&
               owned() && wireCheck(area, plan, Route::Published) &&
               stable() && exclusive(Route::Published) && owned();
    }

    // allowWireWalk permits only the measured NX729J ATOSNS geometry.
    // It cannot turn a failed hardware translation into a software pass.
    bool attach(Reservation slot, Window area, const Config &plan, bool allowWireWalk = false) {
        if (phase != StreamState::Fresh) return false;
        phase = StreamState::Rejected;
        where = slot;
        generation = plan.generation;
        if (!generation || !owned() || audit(io, area, {1, false}, plan) != Status::Ok ||
            !geometry(plan, allowWireWalk) || !unused() || !owned() || !io.cleanToPoC(area.tables, kTableBytes) ||
            audit(io, area, {1, false}, plan) != Status::Ok || !unused()) return false;
        // Never alter global controls, clear a foreign fault, retry or
        // discard a table after a write with an uncertain outcome.
        phase = StreamState::Retained;
        if (!put(0x1800 + where.bank * 4, plan.cba2r) || !put(0x1000 + where.bank * 4, plan.cbar) ||
            !put(cb + 0x10, plan.tcr2) || !put(cb + 0x30, plan.tcr) ||
            !put(cb + 0x20, uint32_t(plan.ttbr0)) || !put(cb + 0x24, uint32_t(plan.ttbr0 >> 32)) ||
            !put(cb + 0x28, 0) || !put(cb + 0x2c, 0) || !put(cb + 0x38, plan.mair) ||
            !put(cb + 0x3c, 0) || !invalidate(plan) || !put(cb, plan.sctlr) || !stable() ||
            (!wire && !checkPages(plan)) ||
            audit(io, area, {1, false}, plan) != Status::Ok ||
            (wire && !wireCheck(area, plan, Route::Empty)) ||
            !same(match(), 0) || !put(route(), where.bank) ||
            (wire && !wireCheck(area, plan, Route::Staged)) ||
            !same(match(), 0) || !put(match(), 0x80000000u | kSid) ||
            (wire && !wireCheck(area, plan, Route::Published)) ||
            !same(route(), where.bank) || !same(cb + 0x58, 0) || !owned()) return false;
        mappedData = area.data;
        mappedTables = area.tables;
        mappedPa = plan.dataPa;
        mappedTtbr = plan.ttbr0;
        phase = StreamState::Mapped;
        return true;
    }
};
} // namespace nx_usb::dma
