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

template<class Owner>
class Stream {
    Owner &io;
    StreamState phase = StreamState::Fresh;
    Reservation where{};
    uint32_t cb = 0;
    uint64_t generation = 0;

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

    bool unused(const Config &plan) {
        uint32_t cr, id0, id1, id2;
        if (!get(0, cr) || !get(0x20, id0) || !get(0x24, id1) || !get(0x28, id2)) return false;
        if ((cr & 0x409) != 0x400 || (id0 & 0x4c000100) != 0x48000000 ||
            (id1 >> 31) || !(id2 & 0x1000) || ((id2 >> 4) & 15) != (plan.tcr2 & 15)) return false;
        const unsigned slots = id0 & 255, banks = id1 & 255, s2 = (id1 >> 16) & 255;
        const unsigned pages = 1u << (((id1 >> 28) & 7) + 1);
        // Never use bank zero, a stage-2-only bank or the reserved last bank.
        if (slots > 128 || where.slot >= slots || banks > 128 || banks < 3 ||
            !where.bank || where.bank < s2 || where.bank >= banks - 1 ||
            pages < 2 || (pages + banks) * 4096 > 0xd0000) return false;
        cb = (pages + where.bank) * 4096;
        for (unsigned i = 0; i < slots; ++i) {
            uint32_t smr, s2cr;
            if (!get(0x800 + i * 4, smr) || !get(0xc00 + i * 4, s2cr)) return false;
            if (i == where.slot && (smr || (s2cr && s2cr != (2u << 16)))) return false;
            if (!(smr & 0x80000000u)) continue;
            if (!((smr ^ kSid) & 0x7fffu & ~(smr >> 16)) ||
                (!(s2cr & 0x30000) && (s2cr & 255) == where.bank)) return false;
        }
        return same(0x1000 + 4 * where.bank, 0) && same(0x1800 + 4 * where.bank, 0) &&
               same(cb, 0) && same(cb + 0x58, 0) && same(cb + 0x8f0, 0) && same(cb + 0x7f4, 0);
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

    bool attach(Reservation slot, Window area, const Config &plan) {
        if (phase != StreamState::Fresh) return false;
        phase = StreamState::Rejected;
        where = slot;
        generation = plan.generation;
        if (!generation || !owned() || audit(io, area, {1, false}, plan) != Status::Ok ||
            !unused(plan) || !owned() || !io.cleanToPoC(area.tables, kTableBytes) ||
            audit(io, area, {1, false}, plan) != Status::Ok || !unused(plan)) return false;
        // Never alter global controls, clear a foreign fault, retry or
        // discard a table after a write with an uncertain outcome.
        phase = StreamState::Retained;
        if (!put(0x1800 + where.bank * 4, plan.cba2r) || !put(0x1000 + where.bank * 4, plan.cbar) ||
            !put(cb + 0x10, plan.tcr2) || !put(cb + 0x30, plan.tcr) ||
            !put(cb + 0x20, uint32_t(plan.ttbr0)) || !put(cb + 0x24, uint32_t(plan.ttbr0 >> 32)) ||
            !put(cb + 0x28, 0) || !put(cb + 0x2c, 0) || !put(cb + 0x38, plan.mair) ||
            !put(cb + 0x3c, 0) || !owned() || !io.store32(cb + 0x610, uint32_t(plan.ttbr0 >> 48)) ||
            !owned() || !io.store32(cb + 0x7f0, 0) || !wait(cb + 0x7f4) ||
            !put(cb, plan.sctlr) || !checkPages(plan) ||
            audit(io, area, {1, false}, plan) != Status::Ok ||
            !same(match(), 0) || !put(route(), where.bank) ||
            !same(match(), 0) || !put(match(), 0x80000000u | kSid) ||
            !same(route(), where.bank) || !same(cb + 0x58, 0) || !owned()) return false;
        phase = StreamState::Mapped;
        return true;
    }
};
} // namespace nx_usb::dma
