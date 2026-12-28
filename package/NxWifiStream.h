// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J Apps SMMU, synchronous UFS handoff only. Adapted from
// SM8550 Sm8550QupDma.c and Arm IHI 0062D.c, sections 10 and 16.
#pragma once
#include "NxWifiDma.h"
#include "NxWifiSelect.h"

namespace nx_wifi {
// The caller holds the shared Apps SMMU lock, keeps PCIe0 powered down
// and pins both allocations. No callback may retain the register mapping.
// A failure after a store retains the allocations until reboot. In
// particular, never retry a partially published SMR on another bank.
template<class Io>
int attach(Io &io, const DmaLayout &layout, uint64_t *tables, Selection &pick, bool &retain,
           Report *report = nullptr) {
    if (retain || !io.idle() || !layout.valid() || !tables || !layout.verify(tables)) return -11;
    auto read = [&](uint32_t off, uint32_t &v) { return io.read(off, v); };
    auto same = [&](uint32_t off, uint32_t v) {
        uint32_t got;
        if (!read(off, got)) return false;
        if (got != v && report) report->mismatch(off, got ^ v);
        return got == v;
    };
    auto put = [&](uint32_t off, uint32_t v) {
        return io.idle() && io.write(off, v) && same(off, v);
    };
    pick = selectStream(read, report);
    if (pick.state != 2) return pick.state;
    if (pick.slot >= 105 || pick.slot == 2 || !pick.bank || pick.bank == 2 || pick.bank >= 61 ||
        !pick.asid || pick.asid > 255 || !pick.vmid || pick.vmid > 255) return -12;
    const uint32_t b = pick.bank, cb = (128 + b) * 4096;
    const uint32_t attr = 0x1000 + 4*b, attr2 = 0x1800 + 4*b;
    const uint32_t smr = 0x800 + 4*pick.slot, s2cr = 0xc00 + 4*pick.slot;
    const uint32_t cbar = 0x1f300 | pick.vmid;
    const uint32_t low = uint32_t(layout.tablesPa), high = uint32_t(layout.tablesPa >> 32) | (pick.asid << 16);
    // IHI 0062D.c pp. 16-333/334. EPD1 disables upper walks. Encode a
    // valid 4 KiB TG1 (10) and T1SZ=32 instead of the reserved TG1=00.
    constexpr uint32_t sctlr = 0xc01027, tcr = 0x80a03020, mair = 0xff;
    uint32_t liveCtl = 0, liveTcr2 = 0;
    auto setTcr2 = [&]() {
        if (!io.idle() || !io.write(cb + 0x10, dmaTcr2) || !read(cb + 0x10, liveTcr2)) return false;
        if (report) report->tcr2 = liveTcr2;
        // NX729J bank 6 returned 0x38061 after writing 0x38001. As on
        // piano, TBI1/TBI0 can both read as one. IHI 0062D.c §16.5.39:
        // these only affect translation requests with full 64-bit tagged
        // addresses. This SMMU has UBS=1, SEP=7 and 32-bit endpoint IOVAs.
        // Do not mask reads on subsequent checks or accept a partial pair.
        static_assert(dmaTcr2 == 0x38001 && dmaBase + dmaPool > dmaBase);
        if (liveTcr2 == dmaTcr2 || liveTcr2 == 0x38061) return true;
        if (report) report->mismatch(cb + 0x10, liveTcr2 ^ dmaTcr2);
        return false;
    };
    auto noFault = [&](bool va64) {
        uint32_t fsr;
        if (!read(cb + 0x58, fsr)) return false;
        if (report) report->fsr = fsr;
        if (survey::faultFree(fsr) && (!va64 || fsr == 0 || fsr == 0x400)) return true;
        if (report) report->mismatch(cb + 0x58, fsr);
        return false;
    };
    auto enable = [&]() {
        if (!io.idle() || !io.write(cb, sctlr) || !read(cb, liveCtl)) return false;
        if (report) report->liveCtl = liveCtl;
        // IHI 0062D.c pp. 16-317/318. SHCFG is unused with M=1 and may
        // read as 00. ASIDPNE is a hint (reads as zero on piano). The
        // chosen ASID and VMID must remain unique even without that hint.
        // Pin the exact accepted value for all three publication checks.
        if (liveCtl == sctlr || liveCtl == 0xc00027 ||
            liveCtl == 0x1027 || liveCtl == 0x27) return true;
        if (report) report->mismatch(cb, liveCtl ^ sctlr);
        return false;
    };
    // ATOSNS=1: no ATS1PR writes or PAR reads. Verify the table reached
    // from the exact TTBR readback, including all unmapped holes. This
    // verifies configuration only. MHI must separately prove transfers.
    auto audit = [&](unsigned phase) {
        return io.idle() && exclusive(read, pick, phase, report) &&
            same(attr2, 1) && same(attr, cbar) && same(cb, liveCtl) &&
            same(cb + 0x10, liveTcr2) && same(cb + 0x30, tcr) &&
            same(cb + 0x20, low) && same(cb + 0x24, high) &&
            same(cb + 0x28, 0) && same(cb + 0x2c, 0) &&
            same(cb + 0x38, mair) && same(cb + 0x3c, 0) &&
            same(cb + 0x7f4, 0) && noFault(true) &&
            layout.verify(tables) && io.idle();
    };
    if (!io.clean() || !layout.verify(tables)) return -13;
    const Selection second = selectStream(read, report);
    if (second.state != 2 || pick.slot != second.slot || b != second.bank ||
        pick.asid != second.asid || pick.vmid != second.vmid ||
        pick.control != second.control || pick.initialCtl != second.initialCtl ||
        !io.idle() || !same(cb, pick.initialCtl) || !noFault(false) ||
        !same(cb + 0x7f4, 0)) return -14;
    retain = true;
    // Bank 6 had E=1 and random disabled attributes on the phone.
    // Follow configureUfsSmmu: clear the unused bank before switching
    // formats, only after the last unchanged and fault-free check.
    if (!put(cb, 0) || !put(attr2, 1) || !put(attr, cbar)) return -15;
    if (!setTcr2() || !put(cb + 0x30, tcr) ||
        !put(cb + 0x20, low) || !put(cb + 0x24, high) ||
        !put(cb + 0x28, 0) || !put(cb + 0x2c, 0) ||
        !put(cb + 0x38, mair) || !put(cb + 0x3c, 0)) return -16;
    // Context-local TLBIALL invalidates stale global entries for our
    // previously unused VMID. No global TLB or stream control writes.
    if (!io.idle() || !same(attr, cbar) || !io.write(cb + 0x618, 0) ||
        !io.write(cb + 0x7f0, 0)) return -17;
    for (unsigned i = 0; ; ++i) {
        uint32_t status;
        if (i == 1000 || !read(cb + 0x7f4, status) || (status & ~1u)) return -17;
        if (!status) break;
        io.delay();
    }
    // The switch to long descriptors can change AFE/TRE (UNK/SBOP,
    // p. 16-320). Until our explicit enable, M must still be clear.
    uint32_t pending;
    if (!read(cb, pending)) return -18;
    if (pending & ~6u) {
        if (report) report->mismatch(cb, pending);
        return -18;
    }
    if (!same(cb + 0x10, liveTcr2) || !noFault(true) || !enable() || !audit(0)) return -18;
    if (!same(smr, 0) || !put(s2cr, b) || !audit(1)) return -19;
    if (!same(smr, 0) || !put(smr, 0x80000000u | dmaSid) || !audit(2)) return -20;
    return 2;
}
} // namespace nx_wifi
