/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "QcomSmem.h"

#define TOC_MAGIC 0x434f5424u   /* "$TOC" */
#define PART_MAGIC 0x54525024u  /* "$PRT" */
#define CANARY 0xa5a5u
#define TOC_HEADER 32u
#define TOC_ENTRY 48u
#define PART_HEADER 32u
#define ENTRY 16u

uint32_t qcom_smem_read32(const QcomSmem *smem, uint32_t offset) {return *(volatile uint32_t *)(smem->base + offset);}
void qcom_smem_write32(const QcomSmem *smem, uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(smem->base + offset) = value;
#if defined(__aarch64__) && defined(KERNEL)
    __asm__ volatile("dmb oshst" ::: "memory");
#endif
}
static uint32_t rd(const QcomSmem *s, uint32_t at) {return qcom_smem_read32(s, at);}
static int fits(uint64_t at, uint64_t length, uint64_t size) {return at <= size && length <= size - at;}
static uint32_t align_up(uint32_t value, uint32_t to) {return (value + to - 1) & ~(to - 1);}

int qcom_smem_partition(const QcomSmem *smem, uint16_t host, uint16_t remote, QcomSmemPartition *out)
{
    if (!smem || !smem->base || ((uintptr_t)smem->base & 3) || !out ||
        smem->size < 0x2000 || (smem->size & 0xfff)) return QcomSmemNoTable;
    const uint32_t toc = smem->size - 0x1000;
    if (rd(smem, toc) != TOC_MAGIC || rd(smem, toc + 4) != 1) return QcomSmemNoTable;
    const uint32_t count = rd(smem, toc + 8);
    if (count > (0x1000 - TOC_HEADER) / TOC_ENTRY) return QcomSmemNoTable;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t e = toc + TOC_HEADER + i * TOC_ENTRY;
        const uint32_t offset = rd(smem, e), size = rd(smem, e + 4), hosts = rd(smem, e + 12), cacheline = rd(smem, e + 16);
        const uint16_t h0 = (uint16_t)hosts, h1 = (uint16_t)(hosts >> 16);
        if (!offset || !size) continue;
        if (!((h0 == host && h1 == remote) || (h0 == remote && h1 == host))) continue;
        if (!fits(offset, size, toc) || size < PART_HEADER + 2 * ENTRY || (offset & 7)) return QcomSmemBadPartition;
        if ((size & 3) || cacheline > size || (cacheline & (cacheline - 1))) return QcomSmemBadPartition;
        if (rd(smem, offset) != PART_MAGIC || rd(smem, offset + 4) != hosts || rd(smem, offset + 8) != size) return QcomSmemBadPartition;
        const uint32_t free_uncached = rd(smem, offset + 12), free_cached = rd(smem, offset + 16);
        if (free_uncached < PART_HEADER || free_uncached > free_cached || free_cached > size) return QcomSmemBadPartition;
        *out = (QcomSmemPartition){offset, size, cacheline ? cacheline : 8u, h0, h1};
        return QcomSmemOk;
    }
    return QcomSmemNoPartition;
}

/* Private partitions are append-only. Sample the published ends as a pair,
 * then check them again before using a hit or treating a miss as free space.
 * A remote publication during a walk invalidates that observation. */
typedef struct {uint32_t lo, hi, offset, size;} Directory;

static int unchanged(const QcomSmem *s, const QcomSmemPartition *p, const Directory *d)
{
    return rd(s, p->offset) == PART_MAGIC &&
           rd(s, p->offset + 4) == (p->host0 | (uint32_t)p->host1 << 16) &&
           rd(s, p->offset + 8) == p->size &&
           rd(s, p->offset + 12) == d->lo && rd(s, p->offset + 16) == d->hi;
}

static int walk(const QcomSmem *s, const QcomSmemPartition *p, uint16_t item, Directory *d)
{
    if (!s || !s->base || ((uintptr_t)s->base & 3) || s->size < 0x2000 || !p ||
        !p->offset || (p->offset & 7) || p->size < PART_HEADER + 2 * ENTRY || (p->size & 3) ||
        !fits(p->offset, p->size, s->size - 0x1000) || !p->cacheline || p->cacheline > p->size ||
        (p->cacheline & (p->cacheline - 1))) return QcomSmemCorrupt;
    *d = (Directory){rd(s, p->offset + 12), rd(s, p->offset + 16), 0, 0};
    if (d->lo < PART_HEADER || d->lo > d->hi || d->hi > p->size ||
        ((d->lo | d->hi) & 3) || !unchanged(s, p, d)) return QcomSmemCorrupt;
    const uint32_t stride = align_up(ENTRY, p->cacheline);
    uint32_t lo = PART_HEADER, hi = p->size;
    while (lo < d->lo || hi > d->hi) {
        const int cached = lo == d->lo;
        uint32_t at;
        if (cached) {
            if (hi - d->hi < stride) return QcomSmemCorrupt;
            /* Some producers leave the next free header below the final data. */
            if (hi != p->size && hi - d->hi == stride) break;
            at = hi - stride;
        } else {
            if (d->lo - lo < ENTRY) return QcomSmemCorrupt;
            at = lo;
        }
        const uint32_t base = p->offset + at;
        const uint32_t tag = rd(s, base), bytes = rd(s, base + 4), pads = rd(s, base + 8);
        const uint32_t prefix = pads >> 16, tail = pads & 0xffff;
        if ((tag & 0xffff) != CANARY || tail >= bytes || (bytes & 3)) return QcomSmemCorrupt;
        uint32_t data;
        if (cached) {
            if (prefix > stride - ENTRY || bytes > at - d->hi) return QcomSmemCorrupt;
            hi = data = at - bytes;
        } else {
            if ((prefix & 3) || prefix > d->lo - at - ENTRY) return QcomSmemCorrupt;
            data = at + ENTRY + prefix;
            if (bytes > d->lo - data) return QcomSmemCorrupt;
            lo = data + bytes;
        }
        if ((tag >> 16) == item) {
            if (d->offset) return QcomSmemCorrupt;
            d->offset = p->offset + data;
            d->size = bytes - tail;
        }
    }
    if (!unchanged(s, p, d)) return QcomSmemCorrupt;
    return d->offset ? QcomSmemOk : QcomSmemMissing;
}

int qcom_smem_find(const QcomSmem *smem, const QcomSmemPartition *p, uint16_t item, uint32_t *offset, uint32_t *size)
{
    Directory d;
    const int rc = walk(smem, p, item, &d);
    if (rc) return rc;
    *offset = d.offset;
    *size = d.size;
    return QcomSmemOk;
}

int qcom_smem_alloc(const QcomSmem *smem, const QcomSmemPartition *p, uint16_t item, uint32_t size)
{
    Directory d;
    const int rc = walk(smem, p, item, &d);
    if (rc == QcomSmemOk) return QcomSmemExists;
    if (rc != QcomSmemMissing) return rc;
    const uint32_t at = d.lo, aligned = align_up(size, 8);
    if (!size || aligned < size || (uint64_t)at + ENTRY + aligned > d.hi) return QcomSmemNoSpace;
    if (!unchanged(smem, p, &d)) return QcomSmemCorrupt;
    qcom_smem_write32(smem, p->offset + at, CANARY | (uint32_t)item << 16);
    qcom_smem_write32(smem, p->offset + at + 4, aligned);
    qcom_smem_write32(smem, p->offset + at + 8, aligned - size);  /* padding_data, padding_header 0 */
    qcom_smem_write32(smem, p->offset + at + 12, 0);
    for (uint32_t i = 0; i < aligned; i += 4) qcom_smem_write32(smem, p->offset + at + ENTRY + i, 0);
    /* The entry is complete before the free mark moves over it. */
    if (!unchanged(smem, p, &d)) return QcomSmemCorrupt;
    qcom_smem_write32(smem, p->offset + 12, at + ENTRY + aligned);
    return QcomSmemOk;
}
