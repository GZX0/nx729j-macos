/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The real UFS-to-FAT glue with host memory, SHA-256 and disk callbacks. */
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "NxWifiStorage.h"
#include "NxBtStorage.h"
#ifndef EFTYPE
#define EFTYPE 79
#endif
#ifndef EAUTH
#define EAUTH 80
#endif

typedef int (*DiskRead)(uint64_t offset, void *out, size_t bytes);
static DiskRead disk;
static NxWifiSha256 hash;
static unsigned allocs, live, fault, lookups;
static int bluetooth;
static uint64_t base, blocks;
static void *allocate(size_t bytes) {
    if (++allocs == fault) return NULL;
    size_t *p = malloc(bytes + sizeof(size_t));
    assert(p);
    *p = bytes;
    ++live;
    return p + 1;
}
static void drop(void *p, size_t bytes) {
    assert(p && live && ((size_t *)p)[-1] == bytes);
    --live;
    free((size_t *)p - 1);
}
#define IOMallocType(T) allocate(sizeof(T))
#define IOMallocData(n) allocate(n)
#define IOFreeType(p, T) drop(p, sizeof(T))
#define IOFreeData(p, n) drop(p, n)

typedef struct { const uint8_t *data; size_t length; } SHA256_CTX;
static void SHA256_Init(SHA256_CTX *ctx) { *ctx = (SHA256_CTX){0}; }
static void SHA256_Update(SHA256_CTX *ctx, const void *data, size_t bytes) {
    assert(!ctx->data && data && bytes);
    ctx->data = data;
    ctx->length = bytes;
}
static void SHA256_Final(uint8_t digest[32], SHA256_CTX *ctx) {
    assert(!hash(ctx->data, ctx->length, digest));
}
static int find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *count) {
    assert(!strcmp(name, bluetooth ? "bluetooth_a" : "modem_a") && !lookups);
    ++lookups;
    *lun = 2; *first = base; *count = blocks;
    return fault != 3;
}
static int read_blocks(uint32_t lun, uint64_t lba, uint32_t n, void *out) {
    assert(lookups && lun == 2 && lba >= base && lba - base < blocks && n && n <= 256 && n <= blocks - (lba - base));
    return disk((lba - base) * 4096, out, n * 4096);
}
static int (*native_ufs_part_find)(const char *, uint32_t *, uint64_t *, uint64_t *);
static int (*native_ufs_part_read)(uint32_t, uint64_t, uint32_t, void *);
#include "WifiStorage.inc"

/* Leave a mounted ADSP cache visible throughout each operation. */
static struct partition adspDisk;
static FatVolume adspVolume;
void storage_configure(uint64_t first, uint64_t count, unsigned failure, DiskRead read, NxWifiSha256 digest) {
    assert(!live);
    bluetooth = 0;
    allocs = lookups = 0;
    fault = failure;
    base = first; blocks = count; disk = read; hash = digest;
    native_ufs_part_find = failure == 4 ? NULL : find;
    native_ufs_part_read = failure == 5 ? NULL : read_blocks;
    gPart = &adspDisk; gVolume = &adspVolume;
    gPart->cached = 123; gVolume->cached_sector = 456;
}
unsigned storage_finish(uint8_t *out, size_t bytes) {
    assert(gPart == &adspDisk && gVolume == &adspVolume && gPart->cached == 123 && gVolume->cached_sector == 456);
    if (out) IOFreeData(out, bytes);
    assert(!live);
    return lookups;
}
int storage_type_error(void) { return EFTYPE; }
int storage_auth_error(void) { return EAUTH; }

int storage_bluetooth(void) {
    bluetooth = 1;
    NxBtStorage volume = {0};
    assert(nx_bt_storage_open(NULL) == EINVAL);
    int rc = nx_bt_storage_open(&volume);
    if (!rc) {
        assert(volume.mount && volume.volume && volume.volume != gVolume && volume.volume->context != gPart);
        assert(volume.scratch && volume.capacity >= 220428 && volume.hash);
        assert(nx_bt_storage_open(&volume) == EINVAL);
        const NxBtVersion version = {0x19, 0x40170200, 0x0200, 0};
        size_t n = 0;
        if (nx_bt_read(volume.volume, &version, NxBtPatch, 0, volume.hash, volume.scratch,
                       volume.capacity, &n) || n != 220428 ||
            nx_bt_read(volume.volume, &version, NxBtNvm, 0x104, volume.hash, volume.scratch,
                       volume.capacity, &n) || n != 9153) rc = EIO;
        nx_bt_storage_close(&volume);
    }
    assert(!volume.volume && !volume.mount && !volume.scratch && !volume.capacity && !volume.hash);
    nx_bt_storage_close(&volume);
    return rc;
}
