// SPDX-License-Identifier: BSD-2-Clause-Patent
// Storage only. The caller must authorize every change, verify the mounted
// Data device and serialize requests in a context where VFS calls may sleep.
#pragma once
#include <stdint.h>

#if defined(KERNEL) && !defined(NX_SCREEN_STORE_HOST_TEST)
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#endif

#if defined(KERNEL) || defined(NX_SCREEN_STORE_HOST_TEST)
namespace nx_screen {
namespace storage {
constexpr char directory[] = "/private/var";
constexpr char path[] = "/private/var/.nx729j-screen-delay-v1";
constexpr uint32_t maximum = 0x7fffffffu;

// The fixed tag, little-endian value and complement detect torn records.
// There are only two valid encodings. File access controls protect writes.
struct Record { uint8_t bytes[16]; };
inline Record encode(uint32_t seconds) {
    Record record{{'N','X','7','2','9','J','S',1}};
    for (unsigned i = 0; i < 4; ++i) {
        record.bytes[8 + i] = uint8_t(seconds >> (8 * i));
        record.bytes[12 + i] = uint8_t(~record.bytes[8 + i]);
    }
    return record;
}

inline bool decode(const Record &record, uint32_t &seconds) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= uint32_t(record.bytes[8 + i]) << (8 * i);
    if (value && value != maximum) return false;
    const Record expected = encode(value);
    for (unsigned i = 0; i < sizeof record.bytes; ++i)
        if (expected.bytes[i] != record.bytes[i]) return false;
    seconds = value;
    return true;
}

inline bool onDevice(vnode_t vp, dev_t dataDev) {
    auto mount = vnode_mount(vp);
    vnode_t device = mount ? vfs_devvp(mount) : nullptr;
    if (!device) return false;
    const bool ok = vnode_specrdev(device) == dataDev;
    vnode_put(device);
    return ok;
}

inline bool validDirectory(vnode_t dir, vfs_context_t ctx, dev_t dataDev) {
    if (vnode_vtype(dir) != VDIR || !onDevice(dir, dataDev)) return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_mode);
    return !vnode_getattr(dir, &va, ctx) && VATTR_IS_SUPPORTED(&va, va_uid) &&
           VATTR_IS_SUPPORTED(&va, va_mode) && !va.va_uid && !(va.va_mode & 0022u);
}

inline bool validFile(vnode_t vp, vfs_context_t ctx, dev_t dataDev, bool created, uint64_t &id) {
    if (vnode_vtype(vp) != VREG || !onDevice(vp, dataDev)) return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_mode);
    VATTR_WANTED(&va, va_nlink);
    VATTR_WANTED(&va, va_data_size);
    VATTR_WANTED(&va, va_fileid);
    if (vnode_getattr(vp, &va, ctx) || !VATTR_IS_SUPPORTED(&va, va_uid) ||
        !VATTR_IS_SUPPORTED(&va, va_mode) || !VATTR_IS_SUPPORTED(&va, va_nlink) ||
        !VATTR_IS_SUPPORTED(&va, va_data_size) || !VATTR_IS_SUPPORTED(&va, va_fileid) ||
        va.va_uid != 0 || (va.va_mode & 07777u) != 0600u || va.va_nlink != 1 ||
        va.va_data_size != (created ? 0u : sizeof(Record)) || !va.va_fileid ||
        (id && id != va.va_fileid)) return false;
    id = va.va_fileid;
    return true;
}

inline bool transfer(vnode_t vp, vfs_context_t ctx, Record &record, bool write) {
    int residual = 0;
    return !vn_rdwr(write ? UIO_WRITE : UIO_READ, vp, reinterpret_cast<char *>(&record),
                    sizeof record, 0, UIO_SYSSPACE, write ? IO_UNIT : 0, vfs_context_ucred(ctx),
                    &residual, vfs_context_proc(ctx)) && !residual;
}

inline bool accessRecord(dev_t dataDev, uint64_t &id, uint32_t &seconds, bool write) {
    if (!dataDev || dataDev == dev_t(-1)) return false;
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t dir = nullptr;
    if (!ctx || vnode_lookup(directory, VNODE_LOOKUP_NOFOLLOW_ANY, &dir, ctx)) return false;
    bool ok = validDirectory(dir, ctx, dataDev);
    vnode_t existing = nullptr, file = nullptr;
    const int mode = write ? FREAD | FWRITE : FREAD;
    bool create = false;
    if (ok) {
        const int rc = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW_ANY, &existing, ctx);
        create = write && rc == ENOENT;
        ok = create || (!rc && validFile(existing, ctx, dataDev, false, id));
    }
    if (ok) {
        // Never truncate or repair a malformed existing record. A concurrent
        // creator or a replacement between lookup and open fails this call.
        const int flags = mode | O_NONBLOCK | (create ? O_CREAT | O_EXCL : 0);
        ok = !vnode_open(path, flags, create ? 0600 : 0, VNODE_LOOKUP_NOFOLLOW_ANY, &file, ctx);
    }
    if (ok) {
        ok = (create || file == existing) && validFile(file, ctx, dataDev, create, id);
        if (ok && !create) {
            Record previous{};
            uint32_t stored = 0;
            ok = transfer(file, ctx, previous, false) && decode(previous, stored) &&
                 validFile(file, ctx, dataDev, false, id);
            if (ok && !write) seconds = stored;
        }
        if (ok && write) {
            Record next = encode(seconds);
            ok = transfer(file, ctx, next, true) && !VNOP_FSYNC(file, MNT_WAIT, ctx) &&
                 validFile(file, ctx, dataDev, false, id);
        }
        if (vnode_close(file, mode, ctx)) ok = false;
        if (ok && create) ok = !VNOP_FSYNC(dir, MNT_WAIT, ctx);
    }
    if (existing) vnode_put(existing);
    vnode_put(dir);
    return ok;
}
} // namespace storage

inline bool loadSeconds(dev_t dataDev, uint32_t &seconds) {
    uint64_t id = 0;
    uint32_t stored = 0;
    const bool ok = storage::accessRecord(dataDev, id, stored, false);
    seconds = ok ? stored : 0;
    return ok;
}

inline bool storeSeconds(dev_t dataDev, uint32_t seconds) {
    if (seconds && seconds != storage::maximum) return false;
    uint64_t id = 0;
    uint32_t verified = 0;
    return storage::accessRecord(dataDev, id, seconds, true) &&
           storage::accessRecord(dataDev, id, verified, false) && verified == seconds;
}
} // namespace nx_screen
#endif
