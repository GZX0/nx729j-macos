/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Passive observations of the AP/LPASS private SMEM partition. A positive
 * delta is a reason to refuse a claim. No result certifies a stopped DSP. */
#ifndef NX729J_ADSP_ACTIVITY_H
#define NX729J_ADSP_ACTIVITY_H
#include "QcomSmem.h"

enum {
    NxAdspSleep = 1,       /* item 606 */
    NxAdspIsland = 2,      /* item 613, host 2 only */
    NxAdspQ6Load = 4       /* item 634, feature 1 */
};

typedef struct {
    uint32_t type, count;
    uint64_t entered, exited, accumulated;
} NxAdspSleepStats;

typedef struct {
    uint32_t present, valid;
    uint32_t offset[3], bytes[3];
    NxAdspSleepStats sleep[2];
    uint32_t headers[15], load;
    uint64_t updated;
} NxAdspActivity;

/* Positive bitmask for advancing counters, zero for no evidence (including
 * missing items), negative for incomparable readings. Caller must use two
 * observations from the same boot and the same SMEM partition. */
static inline int nx_adsp_activity_compare(const NxAdspActivity *a, const NxAdspActivity *b)
{
    if (!a || !b || a->valid != 1 || b->valid != 1 || a->present != b->present ||
        (a->present & ~7u)) return QcomSmemCorrupt;
    int changed = 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (!(a->present & (1u << i))) continue;
        if (a->offset[i] != b->offset[i] || a->bytes[i] != b->bytes[i]) return QcomSmemCorrupt;
        if (i < 2) {
            const NxAdspSleepStats *x = &a->sleep[i], *y = &b->sleep[i];
            if (x->type != y->type || x->count > y->count || x->entered > y->entered ||
                x->exited > y->exited || x->accumulated > y->accumulated) return QcomSmemCorrupt;
            if (x->count != y->count || x->entered != y->entered ||
                x->exited != y->exited || x->accumulated != y->accumulated) changed |= 1 << i;
        } else {
            for (unsigned j = 0; j < 15; ++j)
                if (a->headers[j] != b->headers[j]) return QcomSmemCorrupt;
            if (a->updated > b->updated || (a->updated == b->updated && a->load != b->load))
                return QcomSmemCorrupt;
            if (a->updated < b->updated) changed |= NxAdspQ6Load;
        }
    }
    return changed;
}

/* The SMEM mapping only supports aligned 32-bit accesses. Reject a torn
 * upper half even if the next observation happens to be identical. */
static inline int nx_adsp_activity_u64(const QcomSmem *s, uint32_t at, uint64_t *out)
{
    const uint32_t hi = qcom_smem_read32(s, at + 4);
    const uint32_t lo = qcom_smem_read32(s, at);
    if (hi != qcom_smem_read32(s, at + 4) || (hi == UINT32_MAX && lo == UINT32_MAX))
        return QcomSmemCorrupt;
    *out = ((uint64_t)hi << 32) | lo;
    return 0;
}

/* No allocation, hardware mutex, notification or acknowledgement. Reject
 * motion during the snapshot. Compare two completed snapshots for activity. */
static inline int nx_adsp_activity_sample(const QcomSmem *s, const QcomSmemPartition *p,
                                          NxAdspActivity *out)
{
#ifdef __cplusplus
    const NxAdspActivity empty = {};
#else
    const NxAdspActivity empty = {0};
#endif
    if (!out) return QcomSmemCorrupt;
    *out = empty;
    if (!s || !p || !((p->host0 == QCOM_SMEM_HOST_APPS && p->host1 == 2) ||
                      (p->host1 == QCOM_SMEM_HOST_APPS && p->host0 == 2))) return QcomSmemCorrupt;
    NxAdspActivity first = empty;
    for (unsigned pass = 0; pass < 2; ++pass) {
        NxAdspActivity x = empty;
        const uint16_t ids[] = {606, 613, 634};
        for (unsigned i = 0; i < 3; ++i) {
            uint32_t at = 0, size = 0;
            const int rc = qcom_smem_find(s, p, ids[i], &at, &size);
            if (rc == QcomSmemMissing) continue;
            if (rc) return rc;
            if ((at & 3u) || at < p->offset || at - p->offset >= p->size ||
                size > p->size - (at - p->offset) || at >= s->size || size > s->size - at)
                return QcomSmemCorrupt;
            x.offset[i] = at;
            x.bytes[i] = size;
            x.present |= 1u << i;
            if (i < 2) {
                /* Linux drivers/soc/qcom/qcom_stats.c and A17 sleep_stats.
                 * Only compare stored values, never add elapsed host time. */
                if (size != 32) return QcomSmemCorrupt;
                NxAdspSleepStats *v = &x.sleep[i];
                v->type = qcom_smem_read32(s, at);
                v->count = qcom_smem_read32(s, at + 4);
                if (v->type == UINT32_MAX || v->count == UINT32_MAX ||
                    nx_adsp_activity_u64(s, at + 8, &v->entered) ||
                    nx_adsp_activity_u64(s, at + 16, &v->exited) ||
                    nx_adsp_activity_u64(s, at + 24, &v->accumulated)) return QcomSmemCorrupt;
                continue;
            }
            /* A17 sysmon_subsystem_stats.ko (fec13918...): feature ID in
             * bits 31:28, byte count including the header in bits 27:16.
             * One record per nonzero ID. Preserve order and version. */
            unsigned seen = 0, n = 0;
            while (size) {
                if (size < 4 || n >= 15) return QcomSmemCorrupt;
                const uint32_t h = qcom_smem_read32(s, at);
                const uint32_t len = (h >> 16) & 4095u, id = h >> 28;
                if (!id || (seen & (1u << id)) || len < 4 || (len & 3u) || len > size)
                    return QcomSmemCorrupt;
                x.headers[n++] = h;
                seen |= 1u << id;
                if (id == 1) {
                    if (len < 16) return QcomSmemCorrupt;
                    x.load = qcom_smem_read32(s, at + 4);
                    if (x.load == UINT32_MAX || nx_adsp_activity_u64(s, at + 8, &x.updated))
                        return QcomSmemCorrupt;
                }
                at += len;
                size -= len;
            }
            if (!(seen & (1u << 1))) return QcomSmemCorrupt;
        }
        x.valid = 1;
        if (!pass) first = x;
        else if (nx_adsp_activity_compare(&first, &x) != 0) return QcomSmemCorrupt;
    }
    *out = first;
    return 0;
}
#endif
