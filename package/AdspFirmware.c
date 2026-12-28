// SPDX-License-Identifier: BSD-2-Clause-Patent
// Firmware files for the remote processors (they are never part of the build), from one of two places:
// - "modem:NAME": the device's own split image NAME.b00, NAME.b01, ... in /image of its firmware partition (modem_a, else modem_b), a
//   FAT volume read in place through the UFS driver (read only; nothing is installed and the boot image does not grow);
// - any other path: a file on a mounted volume (such as adsp.mbn installed by the owner below /private/var/firmware), read through VFS.
// Plain reads on the caller's thread. Only the ADSP thread uses the cached
// partition below. Each NX729J radio reader owns a separate mount.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <IOKit/IOLib.h>
#include "FatVolume.h"
#include "QcomMdt.h"
#if defined(NX729J_WCN) && NX729J_WCN
#include <sys/errno.h>
#include <libkern/crypto/sha2.h>
#include "NxWifiStorage.h"
#include "NxBtStorage.h"
#endif

int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);

extern int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));

// ---- the firmware partition ----
struct partition {
    uint32_t lun;
    uint64_t first;
    uint64_t blocks;
    uint64_t cached;  // block in block (UINT64_MAX: none)
    uint8_t block[4096];
};
static struct partition *gPart;
static FatVolume *gVolume;

// Bytes of the partition: whole blocks straight into to, the ends of a range through the one-block cache.
static int partitionRead(void *context, uint64_t offset, void *to, size_t length)
{
    struct partition *p = context;
    uint8_t *out = to;
    const uint64_t size = p->blocks * 4096;
    if (offset > size || length > size - offset) return EIO;
    while (length) {
        const uint64_t lba = offset / 4096;
        const size_t within = (size_t)(offset % 4096);
        if (!within && length >= 4096) {
            const uint32_t n = length / 4096 > 256 ? 256 : (uint32_t)(length / 4096);
            if (!native_ufs_part_read(p->lun, p->first + lba, n, out)) return EIO;
            out += (size_t)n * 4096; offset += (uint64_t)n * 4096; length -= (size_t)n * 4096;
            continue;
        }
        if (p->cached != lba) {
            p->cached = UINT64_MAX;
            if (!native_ufs_part_read(p->lun, p->first + lba, 1, p->block)) return EIO;
            p->cached = lba;
        }
        const size_t take = 4096 - within < length ? 4096 - within : length;
        memcpy(out, p->block + within, take);
        out += take; offset += take; length -= take;
    }
    return 0;
}

#if defined(NX729J_WCN) && NX729J_WCN
// Each request owns both caches, including the FAT sector cache.
// Never borrow the ADSP mount, fall through to slot B, or use VFS.
struct nxRadioMount {
    struct partition disk;
    FatVolume volume;
};
struct nxWifiTarget {
    uint32_t pci, tcsr;
    const NxWifiCaps *caps;
    NxWifiPart part;
};

static int radioSha256(const uint8_t *input, size_t bytes, uint8_t digest[32])
{
    SHA256_CTX hash;
    SHA256_Init(&hash);
    SHA256_Update(&hash, input, bytes);
    SHA256_Final(digest, &hash);
    return 0;
}

static int wifiErrno(NxWifiResult result)
{
    switch (result) {
    case NxWifiOk: return 0;
    case NxWifiUnknownChip: return ENODEV;
    case NxWifiUnknownBoard: return ENOENT;
    case NxWifiReadError: return EIO;
    case NxWifiBadSize:
    case NxWifiBadElf: return EFTYPE;
    case NxWifiBadDigest: return EAUTH;
    default: return EINVAL;
    }
}

// NX729J's A17 bluetooth_a is 6 MiB. Its BPB describes a 64 MiB FAT16
// volume trimmed after the allocated data. Recognize only this layout.
// partitionRead always enforces the actual GPT boundary, including while
// parsing the BPB. No omitted sector is synthesized or read.
static int mountHamilton(struct nxRadioMount *mount)
{
    FatVolume *v = &mount->volume;
    struct partition *p = &mount->disk;
    const uint64_t bytes = p->blocks * 4096;
    if (bytes != (6u << 20)) return fat_mount(v, bytes, partitionRead, p);
    const int rc = fat_mount(v, 64u << 20, partitionRead, p);
    if (rc) return rc;
    v->size = bytes;
    static const uint8_t sectors[4] = {0, 0x40, 0, 0};
    if (p->cached != 0 || p->block[16] != 2 || p->block[19] || p->block[20] ||
        p->block[22] != 3 || p->block[23] || memcmp(p->block + 32, sectors, sizeof sectors) ||
        v->fat32 || v->sector_bytes != 4096 || v->cluster_bytes != 16384 ||
        v->fat_offset != 4096 || v->root_offset != 7 * 4096 || v->root_entries != 512 ||
        v->data_offset != 11 * 4096 || v->clusters != 4093) return FatNotFat;
    const uint32_t present = (uint32_t)((bytes - v->data_offset) / v->cluster_bytes);
    // Compare both FATs and reject allocated or referenced missing clusters.
    // The sector cache is unused until the first fat_open().
    p->cached = UINT64_MAX;
    for (uint32_t at = 0; at < 3 * 4096; at += 4096) {
        if (partitionRead(p, 4096 + at, v->sector, 4096) ||
            partitionRead(p, 4 * 4096 + at, p->block, 4096)) return FatReadError;
        if (memcmp(v->sector, p->block, 4096)) return FatDamaged;
        for (unsigned i = 0; i < 4096; i += 2) {
            const unsigned cluster = (at + i) / 2;
            const unsigned link = v->sector[i] | ((unsigned)v->sector[i + 1] << 8);
            if (cluster >= present + 2 && link) return FatDamaged;
            if (link >= present + 2 && link < 0xfff8) return FatDamaged;
        }
    }
    v->clusters = present;
    return FatOk;
}

static int mountRadio(int bluetooth, struct nxRadioMount **out)
{
    if (!native_ufs_part_find || !native_ufs_part_read) return ENXIO;
    uint32_t lun = 0;
    uint64_t first = 0, blocks = 0;
    if (!native_ufs_part_find(bluetooth ? "bluetooth_a" : "modem_a", &lun, &first, &blocks)) return ENXIO;
    if (!blocks || blocks > UINT64_MAX / 4096 || first > UINT64_MAX - (blocks - 1)) return EFTYPE;

    struct nxRadioMount *mount = IOMallocType(struct nxRadioMount);
    if (!mount) return ENOMEM;
    mount->disk.lun = lun;
    mount->disk.first = first;
    mount->disk.blocks = blocks;
    mount->disk.cached = UINT64_MAX;
    const int fat = bluetooth ? mountHamilton(mount) :
        fat_mount(&mount->volume, blocks * 4096, partitionRead, &mount->disk);
    if (fat) {
        IOFreeType(mount, struct nxRadioMount);
        return fat == FatReadError ? EIO : EFTYPE;
    }
    *out = mount;
    return 0;
}

int nx_bt_storage_open(NxBtStorage *out)
{
    if (!out || out->volume || out->hash || out->scratch || out->capacity || out->mount) return EINVAL;
    struct nxRadioMount *mount = NULL;
    const int rc = mountRadio(1, &mount);
    if (rc) return rc;
    // Larger than the 220428-byte Hamilton 2.0 patch. nx_bt_read checks
    // the exact file size and digest independently for each request.
    const size_t capacity = 224u * 1024;
    uint8_t *buffer = IOMallocData(capacity);
    if (!buffer) {IOFreeType(mount, struct nxRadioMount); return ENOMEM;}
    *out = (NxBtStorage){&mount->volume, radioSha256, buffer, capacity, mount};
    return 0;
}

void nx_bt_storage_close(NxBtStorage *storage)
{
    if (!storage || !storage->mount) return;
    struct nxRadioMount *mount = storage->mount;
    IOFreeData(storage->scratch, storage->capacity);
    IOFreeType(mount, struct nxRadioMount);
    *storage = (NxBtStorage){0};
}

static int readWifiFile(const struct nxWifiTarget *target, uint8_t **bytes, size_t *size)
{
    if (bytes) *bytes = NULL;
    if (size) *size = 0;
    if (!bytes || !size) return EINVAL;
    size_t capacity = NX_WIFI_AMSS_BYTES;
    if (target) {
        NxWifiFile file;
        const int rc = wifiErrno(nx_wifi_select(target->pci, target->tcsr, target->caps, target->part, &file));
        if (rc) return rc;
        capacity = file.bytes;
    }
    struct nxRadioMount *mount = NULL;
    const int rc = mountRadio(0, &mount);
    if (rc) return rc;
    uint8_t *buffer = IOMallocData(capacity);
    if (!buffer) {IOFreeType(mount, struct nxRadioMount); return ENOMEM;}
    size_t verified = 0;
    const NxWifiResult result = target ?
        nx_wifi_read(&mount->volume, target->pci, target->tcsr, target->caps, target->part,
                     radioSha256, buffer, capacity, &verified) :
        nx_wifi_read_candidate(&mount->volume, radioSha256, buffer, capacity, &verified);
    IOFreeType(mount, struct nxRadioMount);
    if (result != NxWifiOk || verified != capacity) {
        IOFreeData(buffer, capacity);
        return result != NxWifiOk ? wifiErrno(result) : EIO;
    }
    *bytes = buffer;
    *size = verified;
    return 0;
}

int nx_wifi_storage_read(uint32_t pci, uint32_t tcsr, const NxWifiCaps *caps,
                         NxWifiPart part, uint8_t **bytes, size_t *size)
{
    // Keep the same target across selection and verification even if a
    // blocking UFS read lets another thread update its own observation.
    const NxWifiCaps copy = caps ? *caps : (NxWifiCaps){0};
    const struct nxWifiTarget target = {pci, tcsr, caps ? &copy : NULL, part};
    return readWifiFile(&target, bytes, size);
}

int nx_wifi_amss_stage(uint8_t **bytes, size_t *size)
{
    return readWifiFile(NULL, bytes, size);
}
#endif

static int mountPartition(void)
{
    static const char *const names[] = {"modem_a", "modem_b"};
    if (gVolume) return 0;
    if (!native_ufs_part_find || !native_ufs_part_read) return ENXIO;
    struct partition *p = IOMallocType(struct partition);
    if (!p) return ENOMEM;
    FatVolume *v = IOMallocType(FatVolume);
    if (!v) {IOFreeType(p, struct partition); return ENOMEM;}
    int rc = ENOENT;
    for (unsigned i = 0; i < 2 && rc; ++i) {
        uint64_t blocks = 0;
        // ENXIO while the UFS driver is not ready yet: the caller tries again later
        if (!native_ufs_part_find(names[i], &p->lun, &p->first, &blocks)) {rc = ENXIO; continue;}
        if (!blocks || blocks > UINT64_MAX / 4096 || p->first > UINT64_MAX - (blocks - 1)) {
            rc = EFTYPE;
            break;
        }
        p->blocks = blocks;
        p->cached = UINT64_MAX;
        rc = fat_mount(v, blocks * 4096, partitionRead, p) ? EFTYPE : 0;
    }
    if (rc) {IOFreeType(p, struct partition); IOFreeType(v, FatVolume); return rc;}
    gPart = p;
    gVolume = v;
    return 0;
}

struct modem_image {
    QcomMdtSplit split;
    FatFile piece[QCOM_MDT_MAX_SEGMENTS];
};

static int pieceRead(void *context, unsigned piece, uint64_t offset, void *to, size_t length)
{
    struct modem_image *m = context;
    return fat_read(gVolume, &m->piece[piece], offset, to, length);
}

static int openModem(const char *name, struct modem_image **image, uint64_t *size)
{
    char path[48];
    int rc = mountPartition();
    if (rc) return rc;
    struct modem_image *m = IOMallocType(struct modem_image);
    if (!m) return ENOMEM;
    snprintf(path, sizeof path, "image/%s.b00", name);
    FatFile headers;
    rc = fat_open(gVolume, path, &headers);
    if (rc == FatNotFound) rc = ENOENT;
    else if (rc) rc = EIO;
    else if (headers.size < 52 || headers.size > 64 * 1024) rc = EFTYPE;
    uint8_t *bytes = rc ? NULL : IOMallocData(headers.size);
    if (!rc && !bytes) rc = ENOMEM;
    if (!rc && fat_read(gVolume, &headers, 0, bytes, headers.size)) rc = EIO;
    if (!rc && qcom_mdt_split(&m->split, bytes, headers.size)) rc = EFTYPE;
    if (bytes) IOFreeData(bytes, headers.size);
    for (unsigned i = 0; !rc && i < m->split.count; ++i) {
        if (!m->split.piece[i].size) continue;
        snprintf(path, sizeof path, "image/%s.b%02u", name, i);
        if (fat_open(gVolume, path, &m->piece[i])) rc = ENOENT;
        else if (m->piece[i].size < m->split.piece[i].size) rc = EFTYPE;
    }
    if (rc) {IOFreeType(m, struct modem_image); return rc;}
    *image = m;
    *size = m->split.size;
    return 0;
}

// ---- both kinds ----
struct sheng_fw {
    vnode_t vnode;
    struct modem_image *modem;
};

int sheng_fw_open(const char *path, void **handle, uint64_t *size)
{
    struct sheng_fw *fw = IOMallocType(struct sheng_fw);
    if (!fw) return ENOMEM;
    fw->vnode = NULLVP;
    fw->modem = NULL;
    int error;
    if (!strncmp(path, "modem:", 6)) {
        error = openModem(path + 6, &fw->modem, size);
    } else {
        vfs_context_t ctx = vfs_context_kernel();
        struct vnode_attr va;
        error = vnode_open(path, FREAD, 0, 0, &fw->vnode, ctx);
        if (!error) {
            VATTR_INIT(&va);
            VATTR_WANTED(&va, va_data_size);
            if ((error = vnode_getattr(fw->vnode, &va, ctx)) || !VATTR_IS_SUPPORTED(&va, va_data_size) || !va.va_data_size) {
                vnode_close(fw->vnode, FREAD, ctx);
                fw->vnode = NULLVP;
                if (!error) error = EFTYPE;
            } else {
                *size = va.va_data_size;
            }
        }
    }
    if (error) {IOFreeType(fw, struct sheng_fw); return error;}
    *handle = fw;
    return 0;
}

int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length)
{
    struct sheng_fw *fw = handle;
    if (fw->modem) return qcom_mdt_split_read(&fw->modem->split, pieceRead, fw->modem, offset, to, length) ? EIO : 0;
    vfs_context_t ctx = vfs_context_kernel();
    uint8_t *out = (uint8_t *)to;
    while (length) {
        const int want = length > (1u << 30) ? (1 << 30) : (int)length;
        int resid = want;
        const int error = vn_rdwr(UIO_READ, fw->vnode, (caddr_t)out, want, (off_t)offset, UIO_SYSSPACE, IO_NOAUTH,
                                  vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
        if (error) return error;
        if (resid == want) return EIO;  /* end of file before the bytes asked for */
        out += want - resid;
        offset += (uint64_t)(want - resid);
        length -= (size_t)(want - resid);
    }
    return 0;
}

void sheng_fw_close(void *handle)
{
    struct sheng_fw *fw = handle;
    if (!fw) return;
    if (fw->modem) IOFreeType(fw->modem, struct modem_image);
    if (fw->vnode) vnode_close(fw->vnode, FREAD, vfs_context_kernel());
    IOFreeType(fw, struct sheng_fw);
}
