// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J Apps SMMU candidate search. See Sm8550AppsSmmu.c (507be685)
// and the stricter publication checks in NxUsbStream.h.
#pragma once
#include "NxUsbDma.h"

namespace nx_usb::dma {
struct Selection {
    int32_t state;
    uint32_t control, id0, id1, id2, slot, bank, asid, smr, s2cr;
};

// Caller holds the Apps SMMU lock and supplies checked 32-bit reads
// relative to 0x15000000. A candidate is not a reservation. Revalidate
// under the same lock before granting the stream to the USB controller.
// -1 is reserved for the caller's mapping or lock failure.
template<class Read>
[[nodiscard]] Selection selectStream(Read read) {
    Selection r{};
    r.state = -2;
    auto get = [&](uint32_t off, uint32_t &value) {
        uint32_t word = 0;
        if (!read(off, word)) return false;
        value = word;
        return true;
    };
    if (!get(0, r.control) || !get(0x20, r.id0) || !get(0x24, r.id1) || !get(0x28, r.id2))
        return r;
    const unsigned slots = r.id0 & 255, banks = r.id1 & 255, s2 = (r.id1 >> 16) & 255;
    const unsigned pages = 1u << (((r.id1 >> 28) & 7) + 1);
    // ARM IHI 0062D.c 4.1.1 and IDR0. ATOSNS only rules out the
    // optional AT registers. Scanning the exact observed implementation
    // is safe without them. This does not authorize stream publication.
    const bool wire = wireLayout(r.control, r.id0, r.id1, r.id2);
    if ((r.control & 0x409) != 0x400 || (!wire && (r.id0 & 0x4c000100) != 0x48000000) ||
        (r.id1 >> 31) || !(r.id2 & 0x1000) || (r.id2 & 15) >= 6 || ((r.id2 >> 4) & 15) >= 6 ||
        !slots || slots > 128 || banks < 3 || banks > 128 || s2 > banks ||
        (pages + banks) * 4096 > 0xd0000) {
        r.state = -3;
        return r;
    }

    enum Bank : uint8_t { Unknown, Routed, Enabled, Disabled };
    Bank usage[128]{};
    unsigned slot = slots;
    uint32_t route = 0;
    for (unsigned i = 0; i < slots; ++i) {
        uint32_t smr, s2cr;
        if (!get(0x800 + 4 * i, smr)) return r;
        if (!(smr & 0x80000000u)) {
            // Never reclaim a partially configured slot. Once a clean
            // slot is found, only valid entries need their S2CR read.
            if (smr || slot != slots) continue;
            if (!get(0xc00 + 4 * i, s2cr)) return r;
            if (!s2cr || s2cr == (2u << 16)) {
                slot = i;
                route = s2cr;
            }
            continue;
        }
        if (!get(0xc00 + 4 * i, s2cr)) return r;
        const unsigned cb = s2cr & 255;
        const bool translated = !(s2cr & 0x30000) && cb < banks;
        // A match in bypass or fault mode still owns the SID.
        if (!((smr ^ kSid) & 0x7fffu & ~(smr >> 16))) {
            r.state = -4;
            r.slot = i;
            r.smr = smr;
            r.s2cr = s2cr;
            if (translated) r.bank = cb;
            return r;
        }
        if (translated) usage[cb] = Routed;
    }
    if (slot == slots) {
        r.state = -5;
        return r;
    }

    unsigned bank = banks;
    uint32_t word;
    for (unsigned i = s2 ? s2 : 1; i < banks - 1; ++i) {
        if (usage[i] == Routed) continue;
        const unsigned cb = (pages + i) * 4096;
        if (!get(cb, word)) return r;
        usage[i] = word & 1 ? Enabled : Disabled;
        if (word) continue;
        // Check CBAR, CBA2R, FSR, TLBSTATUS and ATSR where implemented.
        if (!get(0x1000 + 4 * i, word)) return r;
        if (word) continue;
        if (!get(0x1800 + 4 * i, word)) return r;
        if (word) continue;
        if (!get(cb + 0x58, word)) return r;
        if (word) continue;
        if (!wire) {
            if (!get(cb + 0x8f0, word)) return r;
            if (word) continue;
        }
        if (!get(cb + 0x7f4, word)) return r;
        if (word) continue;
        bank = i;
        break;
    }
    if (bank == banks) {
        r.state = -6;
        return r;
    }

    // Routed or enabled contexts, including bank zero and the reserved
    // last bank, can already use either TTBR ASID. Stage-2-only banks
    // have no S1 ASID. Never follow a pointer from the register file.
    uint32_t busy[8]{};
    auto mark = [&](uint32_t id) { busy[(id >> 5) & 7] |= 1u << (id & 31); };
    for (unsigned i = s2; i < banks; ++i) {
        const unsigned cb = (pages + i) * 4096;
        if (usage[i] == Unknown) {
            if (!get(cb, word)) return r;
            if (!(word & 1)) continue;
        }
        if (usage[i] == Disabled) continue;
        // Conservatively exclude low-byte aliases in both high words.
        if (!get(cb + 0x24, word)) return r;
        mark(word >> 16);
        if (!get(cb + 0x2c, word)) return r;
        mark(word >> 16);
        // AArch32 short descriptors use CONTEXTIDR instead (VA64=EAE=0).
        if (r.id0 & (3u << 24)) continue;
        if (!get(0x1800 + 4 * i, word)) return r;
        if (word & 1) continue;
        if (!get(cb + 0x30, word)) return r;
        if (word >> 31) continue;
        if (!get(cb + 0x34, word)) return r;
        mark(word);
    }
    for (unsigned id = 1; id < 256; ++id) {
        if (busy[id >> 5] & (1u << (id & 31))) continue;
        r.state = 2;
        r.slot = slot;
        r.s2cr = route;
        r.bank = bank;
        r.asid = id;
        return r;
    }
    r.state = -7;
    return r;
}
} // namespace nx_usb::dma
