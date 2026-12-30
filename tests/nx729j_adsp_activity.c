/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Link with package/QcomSmem.c. The fixture is local RAM only. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomSmem.h"

enum { BASE = 0x1000, SPAN = 0x4000, TOC = 0x7000 };
static uint32_t memory[0x8000 / 4], saved[0x8000 / 4];
static QcomSmem smem = {(volatile uint8_t *)memory, sizeof memory};
static QcomSmemPartition part;
static unsigned reads, glitch;
static uint32_t start[3], length[3];

/* Keep the real directory walker. Check each payload access against its
 * item's reported length and change any one read on demand. */
static uint32_t observed(const QcomSmem *s, uint32_t at)
{
    assert(s == &smem && !(at & 3));
    unsigned matches = 0;
    for (unsigned i = 0; i < 3; ++i)
        if (length[i] >= 4 && at >= start[i] && at - start[i] <= length[i] - 4) ++matches;
    assert(matches == 1 && reads < 128);
    return qcom_smem_read32(s, at) ^ (++reads == glitch ? 1u : 0u);
}
#define qcom_smem_read32 observed
#include "NxAdspActivity.h"
#undef qcom_smem_read32

static void put(uint32_t at, uint32_t value)
{
    assert(!(at & 3) && at < sizeof memory);
    memory[at / 4] = value;
}

static void reset(unsigned reverse)
{
    memset(memory, 0, sizeof memory);
    memset(length, 0, sizeof length);
    reads = glitch = 0;
    const unsigned hosts = reverse ? 2 : 2u << 16;
    put(TOC, 0x434f5424); put(TOC + 4, 1); put(TOC + 8, 1);
    put(TOC + 32, BASE); put(TOC + 36, SPAN); put(TOC + 44, hosts); put(TOC + 48, 64);
    put(BASE, 0x54525024); put(BASE + 4, hosts); put(BASE + 8, SPAN);
    put(BASE + 12, 32); put(BASE + 16, SPAN);
    assert(!qcom_smem_partition(&smem, 0, 2, &part));
}

static uint32_t add(unsigned i, unsigned size)
{
    const uint16_t ids[] = {606, 613, 634};
    assert(i < 3 && !qcom_smem_alloc(&smem, &part, ids[i], size));
    assert(!qcom_smem_find(&smem, &part, ids[i], &start[i], &length[i]));
    assert(length[i] == size);
    return start[i];
}

static void fixture(unsigned mask)
{
    reset(mask & 1);
    for (unsigned i = 0; i < 2; ++i) {
        if (!(mask & (1u << i))) continue;
        const uint32_t at = add(i, 32);
        for (unsigned j = 0; j < 8; ++j) put(at + j * 4, j + 1);
    }
    if (mask & 4) {
        const uint32_t at = add(2, 48);
        put(at, 0x201c0001);      /* Q6 event */
        put(at + 28, 0x10100001); /* Q6 load, average zero */
        put(at + 36, UINT32_MAX);
        put(at + 40, 1);
        put(at + 44, 0xf0040000); /* unknown feature, bounded skip */
    }
}

static NxAdspActivity sample(int success)
{
    NxAdspActivity x;
    memset(&x, 0xff, sizeof x);
    reads = 0;
    memcpy(saved, memory, sizeof memory);
    const int rc = nx_adsp_activity_sample(&smem, &part, &x);
    assert(!memcmp(saved, memory, sizeof memory));
    if (success) assert(!rc && x.valid && !nx_adsp_activity_compare(&x, &x));
    else assert(rc < 0 && !x.valid && !x.present && nx_adsp_activity_compare(&x, &x) < 0);
    return x;
}

int main(void)
{
    assert(nx_adsp_activity_sample(&smem, &part, NULL) < 0);
    assert(nx_adsp_activity_compare(NULL, NULL) < 0);
    for (unsigned mask = 0; mask < 8; ++mask) {
        fixture(mask);
        NxAdspActivity a = sample(1);
        assert(a.present == mask);
        if (mask & 1) assert(a.sleep[0].entered == (((uint64_t)4 << 32) | 3));
        if (mask & 2) assert(a.sleep[1].accumulated == (((uint64_t)8 << 32) | 7));
        if (mask & 4) assert(!a.load && a.updated == (((uint64_t)2 << 32) - 1));
        if (mask & 1) put(start[0] + 4, 3);
        if (mask & 2) put(start[1] + 16, 7);
        if (mask & 4) {put(start[2] + 36, 0); put(start[2] + 40, 2);}
        NxAdspActivity b = sample(1);
        assert(nx_adsp_activity_compare(&a, &b) == (int)mask);
        if (mask) assert(nx_adsp_activity_compare(&b, &a) < 0);
    }
    fixture(7);
    NxAdspActivity a = sample(1);
    const unsigned n = reads;
    assert(n > 0);
    for (glitch = 1; glitch <= n; ++glitch) sample(0);
    glitch = 0;
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned j = 1; j < 8; ++j) {
            const uint32_t at = start[i] + 4 * j;
            put(at, j + 2);
            NxAdspActivity b = sample(1);
            assert(nx_adsp_activity_compare(&a, &b) == (1 << i));
            assert(nx_adsp_activity_compare(&b, &a) < 0);
            put(at, j + 1);
        }
    }
    NxAdspActivity b = a;
    ++b.sleep[0].count;
    --b.updated; /* regressions dominate an advancing counter */
    assert(nx_adsp_activity_compare(&a, &b) < 0);
    b = a; ++b.sleep[1].type; assert(nx_adsp_activity_compare(&a, &b) < 0);
    b = a; ++b.load;          assert(nx_adsp_activity_compare(&a, &b) < 0);
    b = a; ++b.headers[1];    assert(nx_adsp_activity_compare(&a, &b) < 0);
    b = a; ++b.bytes[0];      assert(nx_adsp_activity_compare(&a, &b) < 0);
    b = a; ++b.offset[2];     assert(nx_adsp_activity_compare(&a, &b) < 0);
    fixture(5); b = sample(1); assert(nx_adsp_activity_compare(&a, &b) < 0);
    part.host0 = 3; put(BASE + 4, 3); sample(0); /* SLPI also uses 613 */
    fixture(1); put(start[0] - 16, 0); sample(0);
    fixture(1); put(start[0] + 4, UINT32_MAX); sample(0);
    fixture(2); put(start[1] + 24, UINT32_MAX); put(start[1] + 28, UINT32_MAX); sample(0);
    for (unsigned size = 1; size <= 40; ++size) {
        reset(0); add(0, size); sample(size == 32);
        reset(0); const uint32_t at = add(2, size);
        if (size >= 4) put(at, 0x10100001);
        sample(size == 16);
    }
    const uint32_t invalid[] = {0, 0xffffffff, 0x00100000, 0x10000001, 0x10030000,
                                0x100c0000, 0x10110000, 0x10180000, 0x2ffc0000, 0x20100000};
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        reset(0); put(add(2, 16), invalid[i]); sample(0);
    }
    reset(0); uint32_t at = add(2, 32);
    put(at, 0x10100001); put(at + 16, 0x10100002); sample(0);
    reset(0); at = add(2, 76);
    put(at, 0x10100001);
    for (unsigned id = 2; id <= 15; ++id) put(at + 8 + 4 * id, (id << 28) | 0x40000);
    put(at + 72, 0xf0040000); sample(0);
    put(at - 8, 8); length[2] = 72; sample(1);
    /* Reverse-growing cached item with data directly below its header. */
    reset(0);
    at = BASE + SPAN - 64;
    put(at, (613u << 16) | 0xa5a5); put(at + 4, 32); put(at + 8, 48u << 16);
    start[1] = at - 32; length[1] = 32;
    put(BASE + 16, start[1] - BASE);
    assert(sample(1).present == NxAdspIsland);
    printf("NX729J ADSP passive activity passed, %u individual read faults\n", n);
    return 0;
}
