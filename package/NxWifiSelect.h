// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J Apps SMMU, early UFS handoff only. No writes or ATOS reads.
// The caller holds the shared lock across selection, activation and all
// publication checks. A survey cannot detect firmware-locked TLB entries.
#pragma once
#include "NxWifiDma.h"

namespace nx_wifi {
struct Selection {
    int32_t state;
    uint32_t slot, bank, asid, vmid;
};

namespace survey {
constexpr unsigned slots = 105, banks = 70, pages = 128;
static_assert((pages + banks) * 4096 <= 0xd0000 && dmaSid == 0x1401);
// Keep bank 0, firmware's old UFS bank 2, all eight possible UFS
// takeover banks and the shared QUP bypass bank out of consideration.
constexpr bool eligible(unsigned bank) { return bank && bank != 2 && bank < banks - 9; }
constexpr bool empty(uint32_t smr, uint32_t s2cr) {
    return !smr && (!s2cr || s2cr == (2u << 16));
}

struct Tags {
    uint32_t words[8]{};
    void reserve(unsigned n) { words[(n >> 5) & 7] |= 1u << (n & 31); }
    bool used(unsigned n) const { return words[(n >> 5) & 7] & (1u << (n & 31)); }
    unsigned pick() const {
        for (unsigned i = 1; i < 256; ++i) if (!used(i)) return i;
        return 0;
    }
};

// Arm IHI 0062D.c pp. 1-34 and 10-245: S1-only NS non-HYPC contexts
// still have a VMID. On the measured part VMID16S and VMID16EN are clear,
// so it is CBAR[7:0]. Global entries may match across ASIDs in one VMID.
// Do not infer nG from another bank's ASID or dereference its page tables.
template<class Read>
Selection scan(Read &read, const Selection *owner, unsigned phase) {
    auto get = [&](uint32_t off, uint32_t &v) {
        v = UINT32_MAX;
        return read(off, v) && v != UINT32_MAX;
    };
    auto geometry = [&]() -> int32_t {
        uint32_t cr, id0, id1, id2;
        if (!get(0, cr) || !get(0x20, id0) || !get(0x24, id1) || !get(0x28, id2)) return -2;
        return cr == 0x2c0406 && id0 == 0x4c017e69 && id1 == 0x60000046 && id2 == 0x5111 ? 0 : -3;
    };
    auto error = [](int32_t state) -> Selection { return {state, 0, 0, 0, 0}; };
    if (const auto e = geometry()) return error(e);
    bool routed[banks]{};
    unsigned slot = slots, bank = banks;
    for (unsigned i = 0; i < slots; ++i) {
        uint32_t smr, s2cr;
        if (!get(0x800 + 4*i, smr) || !get(0xc00 + 4*i, s2cr)) return error(-2);
        if (owner && i == owner->slot) {
            const uint32_t expected = phase == 2 ? 0x80000000u | dmaSid : 0u;
            if (phase ? (smr != expected || s2cr != owner->bank) : !empty(smr, s2cr))
                return error(-10);
            continue;
        }
        const bool valid = smr & 0x80000000u;
        if (valid && !((smr ^ dmaSid) & 0x7fffu & ~(smr >> 16))) return error(-4);
        if (empty(smr, s2cr)) {
            if (i != 2 && slot == slots) slot = i;
            continue;
        }
        const unsigned type = (s2cr >> 16) & 3, cb = s2cr & 255;
        if (valid && (type == 3 || (!type && cb >= banks))) return error(-8);
        // A staged S2CR with its SMR still invalid is not ours either.
        if (!type && cb < banks) routed[cb] = true;
    }
    if (!owner && slot == slots) return error(-5);
    Tags asids{}, vmids{};
    for (unsigned i = 0; i < banks; ++i) {
        const unsigned cb = (pages + i) * 4096;
        uint32_t ctl, attr, ext, hi0, hi1;
        if (!get(cb, ctl) || !get(0x1000 + 4*i, attr) || !get(0x1800 + 4*i, ext) ||
            !get(cb + 0x24, hi0) || !get(cb + 0x2c, hi1)) return error(-2);
        if (owner && i == owner->bank) {
            if (routed[i] || !(ctl & 1) || attr != (0x1f300u | owner->vmid) ||
                ext != 1 || (hi0 >> 16) != owner->asid || hi1) return error(-10);
            continue;
        }
        if ((ctl & 1) && ((attr & 0x30400u) != 0x10000u || (ext & ~1u))) return error(-8);
        // Include unreferenced contexts, bypass banks and stale firmware
        // state. Reserve low-byte aliases of both possible TTBR ASIDs.
        vmids.reserve(attr);
        asids.reserve(hi0 >> 16);
        asids.reserve(hi1 >> 16);
        if (!(ext & 1) && (routed[i] || ctl || attr)) {
            // AArch32 short descriptors can use CONTEXTIDR instead.
            uint32_t context;
            if (!get(cb + 0x34, context)) return error(-2);
            asids.reserve(context);
        }
        if (owner || bank != banks || !eligible(i) || routed[i] || ctl || attr || ext || hi0 || hi1)
            continue;
        uint32_t fsr, status, lo0, lo1;
        if (!get(cb + 0x58, fsr) || !get(cb + 0x7f4, status) ||
            !get(cb + 0x20, lo0) || !get(cb + 0x28, lo1)) return error(-2);
        if (!fsr && !status && !lo0 && !lo1) bank = i;
    }
    if (const auto e = geometry()) return error(e == -2 ? -2 : -10);
    if (owner) {
        if (asids.used(owner->asid) || vmids.used(owner->vmid)) return error(-10);
        return *owner;
    }
    if (bank == banks) return error(-6);
    const unsigned asid = asids.pick(), vmid = vmids.pick();
    if (!asid) return error(-7);
    if (!vmid) return error(-9);
    return {2, slot, bank, asid, vmid};
}
} // namespace survey

// -2 read failure, -3 wrong hardware, -4 overlapping SID, -5 no slot,
// -6 no bank, -7 no ASID, -8 ambiguous route/context, -9 no private VMID,
// -10 changed selection. No fallback to bank sharing or VMID zero.
template<class Read>
[[nodiscard]] Selection selectStream(Read read) {
    const Selection a = survey::scan(read, nullptr, 0);
    if (a.state != 2) return a;
    const Selection b = survey::scan(read, nullptr, 0);
    if (b.state != 2) return b;
    if (a.slot != b.slot || a.bank != b.bank || a.asid != b.asid || a.vmid != b.vmid)
        return {-10, 0, 0, 0, 0};
    return a;
}

// The caller has enabled the bank and separately verifies the full
// translation state. Check ownership immediately before S2CR (0), before
// SMR (1), and after the SID is live (2), with an idle endpoint throughout.
template<class Read>
[[nodiscard]] bool exclusive(Read read, const Selection &s, unsigned phase) {
    if (phase > 2 || s.state != 2 || s.slot >= survey::slots || s.slot == 2 ||
        !survey::eligible(s.bank) || !s.asid || s.asid > 255 || !s.vmid || s.vmid > 255)
        return false;
    return survey::scan(read, &s, phase).state == 2;
}
} // namespace nx_wifi
