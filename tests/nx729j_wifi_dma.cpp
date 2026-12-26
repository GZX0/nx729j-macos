// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxWifiDma.h"
#include <assert.h>

using namespace nx_wifi;
static uint64_t arena[1026];
static uint64_t *const table = arena + 1;
constexpr uint64_t limit = UINT64_C(1) << 36;
constexpr uint64_t pa = UINT64_C(0x1ffe00000);
constexpr uint32_t mib = 1u << 20;

static void check(const DmaLayout &layout) {
    assert(layout.build(table) && layout.verify(table));
    assert(!table[0] && !table[1] && table[2] == layout.tablesPa + 4099);
    assert(!table[3] && !table[767] && !table[768 + layout.bytes / dmaBlock]);
    assert(arena[0] == 7 && arena[1025] == 9);
    // Walk every 4K subpage including the transition across 8 GiB.
    for (unsigned off = 0; off < layout.bytes; off += 4096) {
        const uint32_t va = 0xa0000000u + off;
        const uint64_t pte = table[512 + ((va >> 21) % 512)];
        assert((pte & 0xfff) == 0xf41 && (pte >> 53) == 3);
        const auto got = (pte & (limit - dmaBlock)) | (va & (dmaBlock - 1));
        assert(got == layout.bufferPa + off);
    }
    for (unsigned i = 0; i < 1024; ++i) {
        table[i] ^= 1;
        assert(!layout.verify(table));
        table[i] ^= 1;
    }
    for (unsigned i = 0; i < 64; ++i) {
        table[768] ^= UINT64_C(1) << i;
        assert(!layout.verify(table));
        table[768] ^= UINT64_C(1) << i;
    }
    assert(layout.verify(table));
}

int main() {
    static_assert(dmaSid == 0x1401 && dmaTcr2 == 0x38001);
    arena[0] = 7; arena[1025] = 9;
    for (unsigned mb = 96; mb <= 128; mb += 2)
        check({0xb0000000, pa, mb * mib});
    check({limit - 8192, 0x100000000, 96 * mib});
    check({0xb0000000, limit - 128 * mib, 128 * mib});
    const DmaLayout invalid[] = {
        {0, pa, 96 * mib}, {0xb0000100, pa, 96 * mib}, {limit - 4096, pa, 96 * mib},
        {0xb0000000, 0, 96 * mib}, {0xb0000000, pa + 4096, 96 * mib},
        {0xb0000000, limit - 94 * mib, 96 * mib}, {pa, pa, 96 * mib},
        {pa - 4096, pa, 96 * mib}, {pa + 96 * mib - 4096, pa, 96 * mib},
        {0xb0000000, pa, 48 * mib}, {0xb0000000, pa, 97 * mib}, {0xb0000000, pa, 130 * mib},
    };
    table[0] = 42;
    for (const auto &layout : invalid)
        assert(!layout.build(table) && !layout.verify(table) && table[0] == 42);
    return 0;
}
