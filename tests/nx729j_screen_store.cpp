// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real adapter with an in-memory VFS. No host file operations.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

enum { VDIR, VREG, VLNK, VOTHER, FREAD=1, FWRITE=2, O_CREAT=4, O_EXCL=8, O_NONBLOCK=16,
       VNODE_LOOKUP_NOFOLLOW_ANY=32, UIO_SYSSPACE=64, UIO_READ=1, UIO_WRITE=2, IO_UNIT=4, MNT_WAIT=1 };
enum { bit_va_uid=1, bit_va_mode=2, bit_va_nlink=4, bit_va_data_size=8, bit_va_fileid=16 };
struct vnode_attr {
    unsigned mask=31, va_uid=0, va_mode=0600;
    uint64_t va_nlink=1, va_data_size=0, va_fileid=10;
};
#define VATTR_INIT(a) (*(a) = vnode_attr{})
#define VATTR_WANTED(a,f) ((void)(a))
#define VATTR_IS_SUPPORTED(a,f) ((a)->mask & bit_##f)

constexpr dev_t data = 13;
struct Node {
    int type=VREG;
    dev_t device=data;
    vnode_attr attrs{};
    unsigned pins=0;
};
using vnode_t = Node *;
using vfs_context_t = int;
enum Fault { None, NoContext, BadParent, NoMount, NoDevice, AttrError, NoOpen, RacingCreate,
             OtherFile, ReadError, ShortRead, WriteError, ShortWrite, CloseError, SyncError,
             DirSyncError, BadLinkAfterWrite, BadModeAfterRead, ChangedId, BadVerify, OldVerify,
             VerifyCloseError, VerifyMissing };
struct Vfs {
    Node dir{VDIR}, file{}, other{}, device{};
    uint8_t contents[16]{};
    bool present=false, open=false;
    unsigned lookups=0, opens=0, closes=0, reads=0, writes=0, fileSyncs=0, dirSyncs=0;
    Fault fault=None;
    Vfs() { dir.attrs.va_mode=0755; }
} fs;

static vfs_context_t vfs_context_kernel() { return fs.fault==NoContext ? 0 : 1; }
static int vfs_context_ucred(int ctx) { return ctx; }
static int vfs_context_proc(int ctx) { return ctx; }
static vnode_t vnode_mount(vnode_t vp) { return fs.fault==NoMount ? nullptr : vp; }
static vnode_t vfs_devvp(vnode_t mount) {
    if (fs.fault==NoDevice) return nullptr;
    ++fs.device.pins;
    fs.device.device=mount->device;
    return &fs.device;
}
static dev_t vnode_specrdev(vnode_t vp) { assert(vp==&fs.device); return vp->device; }
static void vnode_put(vnode_t vp) { assert(vp->pins); --vp->pins; }
static int vnode_vtype(vnode_t vp) { return vp->type; }
static int vnode_getattr(vnode_t vp, vnode_attr *out, int ctx) {
    assert(ctx==1);
    if (fs.fault==AttrError) return EIO;
    *out=vp->attrs;
    return 0;
}
static int vnode_lookup(const char *path, int flags, vnode_t *out, int ctx) {
    assert(flags==VNODE_LOOKUP_NOFOLLOW_ANY && ctx==1);
    ++fs.lookups;
    if (!strcmp(path,"/private/var")) {
        if (fs.fault==BadParent) return EIO;
        *out=&fs.dir;
    } else {
        assert(!strcmp(path,"/private/var/.nx729j-screen-delay-v1"));
        if (!fs.present || (fs.fault==VerifyMissing && fs.writes)) return ENOENT;
        if (fs.file.type==VLNK) return EACCES;
        *out=&fs.file;
    }
    ++(*out)->pins;
    return 0;
}
static int vnode_open(const char *path, int flags, int mode, int lookup, vnode_t *out, int ctx) {
    assert(!strcmp(path,"/private/var/.nx729j-screen-delay-v1"));
    assert(ctx==1 && !fs.open && lookup==VNODE_LOOKUP_NOFOLLOW_ANY);
    assert(fs.dir.pins && (flags&O_NONBLOCK));
    if (fs.fault==NoOpen) return EIO;
    if (flags&O_CREAT) {
        assert(!fs.present && mode==0600 && flags==(FREAD|FWRITE|O_CREAT|O_EXCL|O_NONBLOCK));
        if (fs.fault==RacingCreate) return EEXIST;
        fs.present=true;
    } else {
        assert(fs.present && fs.file.pins && !mode);
        assert(flags==(FREAD|O_NONBLOCK) || flags==(FREAD|FWRITE|O_NONBLOCK));
    }
    ++fs.opens;
    fs.open=true;
    *out=fs.fault==OtherFile ? &fs.other : &fs.file;
    return 0;
}
static int vnode_close(vnode_t, int mode, int ctx) {
    assert(fs.open && ctx==1 && (mode==FREAD || mode==(FREAD|FWRITE)));
    fs.open=false;
    ++fs.closes;
    if (fs.fault==ChangedId && fs.writes) ++fs.file.attrs.va_fileid;
    if (fs.fault==BadVerify && fs.writes) fs.contents[0]^=1;
    if (fs.fault==OldVerify && fs.writes) {
        memset(fs.contents+8,0,4);
        memset(fs.contents+12,0xff,4);
    }
    return fs.fault==CloseError || (fs.fault==VerifyCloseError && mode==FREAD) ? EIO : 0;
}
static int VNOP_FSYNC(vnode_t vp, int flags, int ctx) {
    assert(ctx==1 && flags==MNT_WAIT && fs.writes);
    if (vp==&fs.file) {
        assert(fs.open);
        ++fs.fileSyncs;
        return fs.fault==SyncError ? EIO : 0;
    }
    assert(vp==&fs.dir && !fs.open && fs.fileSyncs);
    ++fs.dirSyncs;
    return fs.fault==DirSyncError ? EIO : 0;
}
static int vn_rdwr(int op, vnode_t file, char *buf, int n, int offset, int seg, int flags,
                   int cred, int *residual, int proc) {
    assert(fs.open && file==&fs.file && n==16 && offset==0 && seg==UIO_SYSSPACE && cred==1 && proc==1);
    if (op==UIO_WRITE) {
        assert(flags==IO_UNIT);
        ++fs.writes;
        if (fs.fault==WriteError) return EIO;
        if (fs.fault==ShortWrite) { *residual=1; return 0; }
        memcpy(fs.contents,buf,16);
        file->attrs.va_data_size=16;
        if (fs.fault==BadLinkAfterWrite) ++file->attrs.va_nlink;
    } else {
        assert(op==UIO_READ && !flags && file->attrs.va_data_size==16);
        ++fs.reads;
        if (fs.fault==ReadError) return EIO;
        memcpy(buf,fs.contents,16);
        if (fs.fault==ShortRead) *residual=1;
        if (fs.fault==BadModeAfterRead) file->attrs.va_mode=0666;
    }
    return 0;
}

#define NX_SCREEN_STORE_HOST_TEST 1
#include "../package/NxScreenStore.h"
using nx_screen::loadSeconds;
using nx_screen::storeSeconds;
constexpr uint32_t never = 0x7fffffffu;

static void balanced() {
    assert(!fs.open && fs.opens==fs.closes && !fs.file.pins && !fs.dir.pins && !fs.device.pins);
}
static void refuse() {
    uint32_t out=never;
    assert(!loadSeconds(data,out) && !out);
    assert(!storeSeconds(data,never) && !fs.writes);
    balanced();
}

// Compile the actual settings entry points with the mock filesystem.
// These stand-ins describe process metadata, never authentication data.
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnNotPermitted, kIOReturnUnsupported, kIOReturnBadArgument,
       kIOReturnError, kIOClientPrivilegeAdministrator, CS_VALID };
static unsigned native_keyevents_stage = 3, panel = 4;
static dev_t native_owner_data_device = data;
static bool native_aks_state_enabled() { return true; }
static bool keybag_data_ready() { return true; }
static bool PE_parse_boot_argn(const char *key, unsigned *value, size_t size) {
    assert(!strcmp(key,"nx-panel") && size==sizeof(*value));
    *value=panel;
    return true;
}
struct IOLock { bool busy=false; };
static IOLock testLock;
static IOLock *IOLockAlloc() { return &testLock; }
static void IOLockFree(IOLock *) {}
static void IOLockLock(IOLock *l) { assert(!l->busy); l->busy=true; }
static void IOLockUnlock(IOLock *l) { assert(l->busy); l->busy=false; }
static int current_task() { return 1; }
static int current_proc_EXTERNAL() { return 2; }
static unsigned flags=CS_VALID;
static unsigned proc_selfcsflags() { return flags; }
static bool platform=true, admin=true, permitted=true;
static const char *tool="com.apple.sysadminctl";
static bool csproc_get_platform_binary(int p) { assert(p==2); return platform; }
static const char *csproc_get_identity(int p) { assert(p==2); return tool; }
using OSObject = int;
static OSObject token, other;
static OSObject *const kOSBooleanTrue=&token;
static bool wrongValue;
static unsigned references;
static void drop(OSObject *ptr) {
    if (ptr) { assert(references==1); --references; }
}
#if defined(IOKIT_ENABLE_SHARED_PTR)
// The return type has no get(). A local must use the concrete owner.
struct Returned { OSObject *ptr; };
template<class T> struct OSSharedPtr {
    T *ptr;
    OSSharedPtr(Returned value):ptr(value.ptr) {}
    OSSharedPtr(const OSSharedPtr &) = delete;
    ~OSSharedPtr() { drop(ptr); }
    T *get() const { return ptr; }
};
#else
using Returned = OSObject *;
#define OSSafeReleaseNULL(p) do { drop(p); (p)=nullptr; } while (0)
#endif
struct IOUserClient {
    static IOReturn clientHasPrivilege(int task, int privilege) {
        assert(task==1 && privilege==kIOClientPrivilegeAdministrator);
        return admin ? kIOReturnSuccess : kIOReturnNotPermitted;
    }
    static Returned copyClientEntitlement(int task, const char *key) {
        assert(task==1 && !strcmp(key,"com.apple.private.admin.writeconfig"));
        assert(!references);
        references=unsigned(permitted);
        return Returned{!permitted ? nullptr : wrongValue ? &other : kOSBooleanTrue};
    }
};
static const uint8_t delay[]={0x31,20,0x30,10,0x0c,2,'g','p',2,4,0x7f,0xff,0xff,0xff,
                             0x30,6,0x0c,1,'p',4,1,0};
static const uint8_t immediate[]={0x31,17,0x30,7,0x0c,2,'g','p',2,1,0,
                                 0x30,6,0x0c,1,'p',4,1,0};
static int native_aks_keybag_copyin(uint64_t address, void *dst, size_t size) {
    assert(address==1 || address==2);
    assert(size==(address==1 ? sizeof delay : sizeof immediate));
    memcpy(dst,address==1 ? delay : immediate,size);
    return 0;
}
#include "../package/NxScreenSettings.inc"
static void settings() {
    fs=Vfs{};
    uint64_t off[]={uint64_t(-3),1,sizeof delay}, on[]={uint64_t(-3),2,sizeof immediate};
    assert(nx_screen_seconds()==0 && !fs.present);
    auto denied=[&]() {
        assert(nx_screen_configure(off,3,0)==kIOReturnNotPermitted);
        assert(!fs.present && !fs.writes);
    };
    admin=false; denied(); admin=true;
    flags=0; denied(); flags=CS_VALID;
    platform=false; denied(); platform=true;
    permitted=false; denied(); permitted=true;
    wrongValue=true; denied(); wrongValue=false;
    tool="example"; denied(); tool="com.apple.sysadminctl";
    panel=3; denied(); panel=4;
    native_keyevents_stage=0; denied(); native_keyevents_stage=3;
    assert(nx_screen_configure(off,3,0)==0 && nx_screen_seconds()==never);
    assert(!nx_screen_idle_delay(8,off[0])); // preference writer is not loginwindow
    tool="com.apple.loginwindow";
    assert(nx_screen_idle_delay(8,off[0]) && nx_screen_idle_delay(8,uint32_t(-3)));
    assert(!nx_screen_idle_delay(32,off[0]) && !nx_screen_idle_delay(9,off[0]));
    assert(!nx_screen_idle_delay(8,uint64_t(-6)) && !nx_screen_idle_delay(8,501));
    assert(!nx_screen_idle_delay(8,0x12fffffffdull));
    platform=false; assert(!nx_screen_idle_delay(8,off[0])); platform=true;
    flags=0; assert(!nx_screen_idle_delay(8,off[0])); flags=CS_VALID;
    fs.fault=ReadError; assert(!nx_screen_idle_delay(8,off[0])); fs.fault=None;
    assert(nx_screen_configure(on,3,0)==kIOReturnNotPermitted);
    tool="com.apple.sysadminctl";
    assert(nx_screen_configure(on,3,0)==0 && nx_screen_seconds()==0);
    tool="com.apple.loginwindow"; assert(!nx_screen_idle_delay(8,off[0]));
    tool="com.apple.sysadminctl";
    fs.fault=SyncError;
    assert(nx_screen_configure(off,3,0)==kIOReturnError);
    fs.fault=None;
    assert(nx_screen_seconds()==0);
    assert(nx_screen_configure(on,3,0)==0 && nx_screen_seconds()==0);
    assert(nx_screen_configure(off,3,0)==0 && nx_screen_seconds()==never);
    ++native_owner_data_device;
    assert(!nx_screen_seconds());
    native_owner_data_device=data;
    assert(!testLock.busy && !references);
    balanced();
    fs=Vfs{};
}
int main() {
    settings();
    uint32_t out=never;
    assert(!loadSeconds(data,out) && !out && !fs.present && !fs.opens);
    balanced();
    fs=Vfs{};
    assert(!storeSeconds(data,1) && !storeSeconds(data,0x80000000u) && !storeSeconds(data,~0u));
    assert(!storeSeconds(0,never) && !storeSeconds(dev_t(-1),never) && !fs.lookups);
    assert(!storeSeconds(data+1,never) && !fs.present);
    assert(storeSeconds(data,never) && fs.writes==1 && fs.reads==1 && fs.opens==2);
    assert(fs.fileSyncs==1 && fs.dirSyncs==1 && loadSeconds(data,out) && out==never);
    balanced();
    Vfs good=fs;
    good.writes=0;
    assert(storeSeconds(data,0) && loadSeconds(data,out) && out==0);
    assert(fs.fileSyncs==2 && fs.dirSyncs==1 && fs.writes==2);
    assert(storeSeconds(data,never) && loadSeconds(data,out) && out==never);
    balanced();
    // A single flipped bit in either valid encoding must fail closed.
    for (unsigned value=0; value<2; ++value) {
        fs=Vfs{};
        assert(storeSeconds(data,value ? never : 0));
        fs.writes=0;
        for (unsigned bit=0; bit<128; ++bit) {
            fs.contents[bit/8]^=uint8_t(1u<<(bit%8));
            refuse();
            fs.contents[bit/8]^=uint8_t(1u<<(bit%8));
        }
    }
    fs=good; fs.contents[8]^=1; fs.contents[12]^=1; refuse();
    for (unsigned mask=1; mask<=16; mask<<=1) {
        fs=good; fs.file.attrs.mask &= ~mask; refuse();
    }
    fs=good; fs.file.device++; refuse();
    fs=good; fs.dir.device++; refuse();
    fs=good; fs.dir.attrs.va_mode=0777; refuse();
    fs=good; fs.dir.attrs.va_uid=501; refuse();
    fs=good; fs.dir.type=VLNK; refuse();
    fs=good; fs.file.type=VLNK; refuse();
    fs=good; fs.file.type=VOTHER; refuse();
    fs=good; fs.file.attrs.va_uid=501; refuse();
    fs=good; fs.file.attrs.va_mode=0644; refuse();
    fs=good; fs.file.attrs.va_mode=04600; refuse();
    fs=good; fs.file.attrs.va_nlink=(uint64_t(1)<<32)+1; refuse();
    fs=good; fs.file.attrs.va_nlink=2; refuse();
    fs=good; fs.file.attrs.va_data_size=0; refuse();
    fs=good; fs.file.attrs.va_data_size=17; refuse();
    const Fault before[]={NoContext,BadParent,NoMount,NoDevice,AttrError,NoOpen,OtherFile,
                          ReadError,ShortRead,BadModeAfterRead};
    for (auto fault:before) { fs=good; fs.fault=fault; refuse(); }
    fs=good; fs.fault=CloseError; out=never;
    assert(!loadSeconds(data,out) && !out);
    balanced();
    const Fault during[]={RacingCreate,WriteError,ShortWrite,CloseError,SyncError,DirSyncError,
                          BadLinkAfterWrite,ChangedId,BadVerify,OldVerify,VerifyCloseError,VerifyMissing};
    for (auto fault:during) {
        fs=Vfs{}; fs.fault=fault;
        assert(!storeSeconds(data,never));
        balanced();
    }
}
