// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only preflight for a new VMID 0 domain on the NX729J Apps SMMU.
// No stream, page-table pointer, TLB maintenance or VMID allocation.
#pragma once
#include "NxUsbDma.h"

namespace nx_usb::dma {
struct Isolation {
    // -1 no observation, -2 read failure, -3 wrong implementation,
    // -4 changed, -5 unknown active format, -6 possible global alias.
    // 2 means no visible conflict. This is not a lease or a TLB audit.
    int32_t state = -1;
    uint32_t enabled = 0, aliases = 0, first = UINT32_MAX, unsupported = 0;
};

// ARM IHI 0062D.c table 2-5 and pp. 2-73, 2-78, 10-245. A global
// NS S1 entry can be shared across ASIDs and banks in one VMID. A bank
// without a current route can still hold translations. Do not infer nG
// from its ASID or the pages of the prospective new client.
//
// Call under the shared Apps SMMU lock, with checked 32-bit reads
// relative to 0x15000000. This is only for preparation, before enabling
// the new context. There is no exemption for a caller-selected bank.
template<class Read>
[[nodiscard]] Isolation inspectIsolation(Read read) {
    constexpr unsigned count = 70, base = 128 * 4096;
    static_assert(base + count * 4096 <= 0xd0000);
    struct Bank { uint32_t sctlr, cbar, cba2r; };
    Bank banks[count]{};
    auto get = [&](uint32_t offset, uint32_t &word) {
        word = UINT32_MAX;
        return read(offset, word) && word != UINT32_MAX;
    };
    // The exact Wire layout has S1 only, 70 NS banks, 4K pages and
    // 8-bit VMIDs (IDR2.VMID16S and sCR0.VMID16EN both clear).
    auto geometry = [&](bool initial) -> int32_t {
        uint32_t cr, id0, id1, id2;
        if (!get(0, cr) || !get(0x20, id0) || !get(0x24, id1) || !get(0x28, id2)) return -2;
        return wireLayout(cr, id0, id1, id2) ? 0 : (initial ? -3 : -4);
    };
    if (const auto error = geometry(true)) return {error};
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < count; ++i) {
            Bank b{};
            if (!get(base + i * 4096, b.sctlr)) return {-2};
            if (pass && banks[i].sctlr != b.sctlr) return {-4};
            if (b.sctlr & 1u) {
                if (!get(0x1000 + 4 * i, b.cbar) || !get(0x1800 + 4 * i, b.cba2r)) return {-2};
                if (pass && (banks[i].cbar != b.cbar || banks[i].cba2r != b.cba2r)) return {-4};
            }
            if (!pass) banks[i] = b;
        }
        if (const auto error = geometry(false)) return {error};
    }
    Isolation result{};
    for (unsigned i = 0; i < count; ++i) {
        const Bank &b = banks[i];
        if (!(b.sctlr & 1u)) continue;
        ++result.enabled;
        // Ordinary stage 1 with stage 2 bypass only. Do not interpret
        // HYPC/E2HC, MONC or unexpected CBA2R bits as a private VMID.
        if ((b.cbar & 0x30400u) != 0x10000u || (b.cba2r & ~1u)) {
            ++result.unsupported;
        } else if (!(b.cbar & 0xffu)) {
            if (!result.aliases) result.first = i;
            ++result.aliases;
        }
    }
    result.state = result.unsupported ? -5 : result.aliases ? -6 : 2;
    return result;
}

// A clean scan alone cannot exclude locked entries, future mappings
// or a concurrent owner. isolatedVm must attest no locked entries and
// lifetime exclusivity of the ASID and absence of global aliases under
// the same platform grant. The caller still owns invalidation and sync.
template<class Bus, class Read>
[[nodiscard]] bool verifyIsolation(Bus &bus, uint64_t lease, Read read) {
    auto granted = [&] {
        return lease && bus.peripheralHeld(lease) && bus.isolatedVm(lease);
    };
    if (!granted()) return false;
    auto checked = [&](uint32_t off, uint32_t &word) {
        return granted() && read(off, word);
    };
    return inspectIsolation(checked).state == 2 && granted();
}
} // namespace nx_usb::dma
