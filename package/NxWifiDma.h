// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 pcie@1c00000/cnss_pci_iommu_group0. PCI requester 01:00.0
// uses SID 0x1401, coherent memory, and the 256 MiB IOVA pool at 0xa0000000.
// These are endpoint addresses, not CPU physical addresses or the PCI BAR.
#pragma once
#include <stdint.h>

namespace nx_wifi {
constexpr uint32_t dmaBase = 0xa0000000u, dmaPool = 0x10000000u, dmaBlock = 2u << 20;
constexpr uint32_t dmaRoot = dmaBase >> 30, dmaFirst = (dmaBase >> 21) & 511;
static_assert(dmaRoot == 2 && dmaFirst == 256 && dmaFirst + dmaPool / dmaBlock <= 512,
              "WCN7850 DMA must stay inside a single L2 table");
constexpr bool validWindow(uint32_t base, uint32_t bytes) {
    return base == dmaBase && bytes >= (96u << 20) && bytes <= (128u << 20) && !(bytes % dmaBlock);
}

// IDR0.ATOSNS is set on the observed phone. The UFS patch removes
// the tablet's temporary pass-through and unconditional translation
// operations. Only build a private, inactive table here. This header
// does not authorize the endpoint or publish a stream.
constexpr uint32_t dmaSid = 0x1401, dmaTcr2 = (7u << 15) | 1u; // SEP=7 for bit 31, 36-bit OAS

struct DmaLayout {
    uint64_t tablesPa, bufferPa;
    uint32_t bytes;
    // This helper is limited to the board's 36-bit physical range, the
    // standard cached coherent mapping, and two contiguous 4 KiB tables.
    bool valid() const {
        constexpr uint64_t top = UINT64_C(1) << 36;
        return validWindow(dmaBase, bytes) && tablesPa >= 0x80000000 && !(tablesPa & 4095) &&
               bufferPa >= 0x80000000 && !(bufferPa % dmaBlock) &&
               tablesPa <= top - 8192 && bufferPa <= top - bytes &&
               (tablesPa + 8192 <= bufferPa || bufferPa + bytes <= tablesPa);
    }
    // Inspect all holes and block descriptors independently, without
    // dereferencing physical addresses from the live tables.
    bool verify(const volatile uint64_t *words) const {
        if (!words || !valid()) return false;
        for (unsigned i = 0; i < 512; ++i) {
            if (words[i] != (i == dmaRoot ? (tablesPa + 4096) | 3 : 0)) return false;
            const uint64_t entry = words[512 + i];
            const uint64_t va = (uint64_t(dmaRoot) << 30) + (uint64_t(i) << 21);
            if (va < dmaBase || va >= uint64_t(dmaBase) + bytes) {
                if (entry) return false;
                continue;
            }
            constexpr uint64_t address = UINT64_C(0xfffe00000);
            // PXN, UXN, nG, AF, inner shareable, RW, MAIR[0], block.
            if ((entry & ~address) != ((UINT64_C(3) << 53) | 0xf41) ||
                (entry & address) != bufferPa + (va - dmaBase)) return false;
        }
        return true;
    }
    bool build(uint64_t *words) const {
        if (!words || !valid()) return false;
        for (unsigned i = 0; i < 1024; ++i) words[i] = 0;
        words[dmaRoot] = (tablesPa + 4096) | 3;
        constexpr uint64_t flags = (UINT64_C(3) << 53) | (1u << 11) | (1u << 10) |
                                   (3u << 8) | (1u << 6) | 1u;
        for (unsigned i = 0; i < bytes / dmaBlock; ++i)
            words[512 + dmaFirst + i] = (bufferPa + uint64_t(i) * dmaBlock) | flags;
        return verify(words);
    }
};
} // namespace nx_wifi
