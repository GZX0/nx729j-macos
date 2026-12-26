// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the firmware partition reader with a host file standing in for UFS.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FatVolume.h"
#include "QcomMdt.h"
#ifndef EFTYPE
#define EFTYPE 79
#endif
static unsigned allocs, live, reject, reads;
static uint64_t first = 100, blocks;
static FILE *disk;
static void *allocate(size_t size) {
    if (++allocs == reject) return NULL;
    ++live;
    return calloc(1, size);
}
static void drop(void *p) { assert(live && p); --live; free(p); }
#define IOMallocType(T) allocate(sizeof(T))
#define IOMallocData(size) allocate(size)
#define IOFreeType(p, type) drop(p)
#define IOFreeData(p, size) drop(p)
static int find(const char *name, uint32_t *lun, uint64_t *base, uint64_t *count) {
    if (strcmp(name, "modem_a")) return 0;
    *lun = 2; *base = first; *count = blocks;
    return 1;
}
static int read_disk(uint32_t lun, uint64_t lba, uint32_t n, void *dst) {
    assert(lun == 2 && lba >= first && lba-first < blocks && n <= blocks-(lba-first));
    ++reads;
    return disk && !fseek(disk, (long)((lba-first)*4096), SEEK_SET) && fread(dst, 4096, n, disk) == n;
}
static int (*native_ufs_part_find)(const char *, uint32_t *, uint64_t *, uint64_t *) = find;
static int (*native_ufs_part_read)(uint32_t, uint64_t, uint32_t, void *) = read_disk;
#include "Partition.inc"

static void reset(void) {
    if (gVolume) { drop(gVolume); drop(gPart); }
    assert(!live);
    gVolume = NULL; gPart = NULL; reject = allocs = 0;
}
static void image(const char *name) {
    struct modem_image *m = NULL;
    uint64_t size = 0;
    for (reject = 1; reject <= 4; ++reject) {
        const unsigned failure = reject;
        assert(openModem(name, &m, &size) == ENOMEM && !m && !size);
        reset();
        reject = failure;
    }
    reject = 0;
    assert(!openModem(name, &m, &size) && size && m && live == 3);
    uint8_t b;
    for (unsigned i = 0; i < m->split.count; ++i) {
        uint64_t n = m->split.piece[i].size;
        if (n) {
            assert(!pieceRead(m, i, 0, &b, 1));
            assert(!pieceRead(m, i, n-1, &b, 1));
        }
    }
    const unsigned prior = reads;
    assert(partitionRead(gPart, blocks*4096-1, &b, 2) == EIO);
    assert(partitionRead(gPart, UINT64_MAX, &b, 1) == EIO && reads == prior);
    drop(m); reset();
}
int main(int argc, char **argv) {
    blocks = 0;
    assert(mountPartition() == EFTYPE && !live && !reads);
    blocks = UINT64_MAX/4096 + 1;
    assert(mountPartition() == EFTYPE && !live && !reads);
    blocks = 2; first = UINT64_MAX;
    assert(mountPartition() == EFTYPE && !live && !reads);
    first = 100;
    for (unsigned i = 1; i <= 2; ++i) {
        reject = i; allocs = 0;
        assert(mountPartition() == ENOMEM && !live && !reads);
    }
    reset();
    if (argc == 2) {
        disk = fopen(argv[1], "rb");
        assert(disk && !fseek(disk, 0, SEEK_END));
        long bytes = ftell(disk);
        assert(bytes > 0 && !(bytes % 4096));
        blocks = (uint64_t)bytes / 4096;
        image("adsp_dtb");
        image("adsp");
        fclose(disk);
    }
}
