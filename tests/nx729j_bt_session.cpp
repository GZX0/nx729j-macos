// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxBtSession.h"
#if NX729J_WCN
#include "NxBtStorage.h"
#else
#include "BluetoothFirmware.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct qbt { qbt_info info; };
extern "C" void qbt_get_info(const qbt *q, qbt_info *out) { *out = q->info; }

static constexpr char patch[] = "qca/hmtbtfw20.tlv";
static constexpr char nvm[] = "qca/hmtnv20.b14";
static constexpr char wide[] = "qca/hmtnv20.b104";
static constexpr char generic[] = "qca/hmtnv20.bin";
static unsigned opens;
static bool damaged;

// Stub storage and the digest callback. Exercise the real selector, TLV
// validator and nx_bt_read without shipping or reading device firmware.
static int unused(void *, uint64_t, void *, size_t) { assert(false); return -1; }
extern "C" int fat_open(FatVolume *, const char *name, FatFile *file) {
    ++opens;
    if (!strcmp(name, "image/hmtbtfw20.tlv")) *file = {1, 220428, 0};
    else if (!strcmp(name, "image/hmtnv20.b14")) *file = {2, 9084, 0};
    else if (!strcmp(name, "image/hmtnv20.b104")) *file = {3, 9153, 0};
    else return FatNotFound;
    return 0;
}
extern "C" int fat_read(FatVolume *, const FatFile *file, uint64_t offset, void *out, size_t bytes) {
    assert(!offset && file->size == bytes);
    auto *buf = static_cast<uint8_t *>(out);
    memset(buf, 0, bytes);
    auto le = [buf](unsigned at, size_t word) {
        for (unsigned i = 0; i < 4; ++i) buf[at + i] = uint8_t(word >> (8 * i));
    };
    if (file->first_cluster == 1) {
        le(0, ((bytes - 4) << 8) | 1);
        le(4, bytes - 36);
        le(8, bytes - 72);
        le(12, 1 | (3 << 16));
        le(16, 0x19 | (0x200 << 16));
        le(20, 0x587b);
    } else {
        le(0, ((bytes - 4) << 8) | 2);
        le(4, 2 | (6 << 16));
        le(22, 17 | (3 << 16));
        le(37, 27 | ((bytes - 49) << 16));
    }
    return 0;
}
static int digest(const uint8_t *, size_t length, uint8_t out[32]) {
    const char *hex = length == 220428 ? "472d33520e92fa8f3ec5df2fdffeb62b2530e6d0c1c40c80c4af8affaf7f28df" :
                      length == 9084 ? "c8ad459c4ff83d8d70be9cbab51638fb0e65c47c3d1b4ddc57376533fa6a51ad" :
                      "0f83bf48f6ce886e36c7c68f202704769056bbac1cf19860963657a17e9a6aed";
    auto digit = [](char c) { return c < 'a' ? c - '0' : c - 'a' + 10; };
    for (unsigned i = 0; i < 32; ++i) out[i] = uint8_t(16 * digit(hex[2*i]) + digit(hex[2*i + 1]));
    if (damaged) out[0] ^= 1;
    return 0;
}

// The actual callbacks and the qbt_boot call site in BluetoothProbe.cpp.
// Neither test configuration runs the rest of powerOn or any hardware code.
namespace {
#include "Callbacks.inc"
static int boot(qbt *core) {
    struct { qbt *core; uint8_t address[6]; bool initializing; } bt{core, {}, true};
    int e = 0;
#include "BootCall.inc"
    assert(!bt.initializing);
    return e;
}
}

#if NX729J_WCN
enum class Case { Good, OpenError, BadMount, BeforePatch, NoNvm, BadNvm, AfterNvm, HeldPatch, HeldNvm };
static Case scenario;
static unsigned mounts, closes, boots;
static uint8_t probeBytes[220428];
static FatVolume mounted;
extern "C" int nx_bt_storage_open(NxBtStorage *s) {
    assert(!s->volume && !s->hash && !s->scratch && !s->capacity && !s->mount);
    assert(mounts == closes);
    ++mounts;
    mounted.read = unused;
    *s = {&mounted, digest, probeBytes, sizeof probeBytes, &mounted};
    if (scenario == Case::BadMount) s->hash = nullptr;
    return scenario == Case::OpenError ? ENOMEM : 0;
}
extern "C" void nx_bt_storage_close(NxBtStorage *s) {
    assert(nxFirmware.session.idle() && s->mount == &mounted && mounts == closes + 1);
    ++closes;
    *s = {};
}
extern "C" int qbt_boot(qbt *core, uint32_t speed, const uint8_t address[6]) {
    assert(core && speed == 3200000 && address && mounts == closes + 1);
    ++boots;
    if (scenario == Case::BeforePatch) return -ENXIO;
    const uint8_t *data = nullptr;
    size_t length = 0;
    assert(!firmware(nullptr, patch, &data, &length));
    assert(data == probeBytes && length == sizeof probeBytes);
    if (scenario == Case::HeldPatch) return -EAGAIN;
    firmwarePut(nullptr, data, length);
    assert(mounts == closes + 1);
    if (scenario == Case::NoNvm) return 0;
    if (scenario == Case::BadNvm) {
        assert(firmware(nullptr, generic, &data, &length) < 0 && !data && !length);
        return 0;
    }
    assert(!firmware(nullptr, nvm, &data, &length));
    assert(data == probeBytes && length == 9084);
    if (scenario == Case::HeldNvm) return 0;
    firmwarePut(nullptr, data, length);
    assert(mounts == closes + 1);
    return scenario == Case::AfterNvm ? -ENXIO : 0;
}
static void checkBoot(qbt *core) {
    const struct { Case test; int result; } cases[] = {
        {Case::OpenError, -ENOMEM}, {Case::BadMount, -EINVAL}, {Case::BeforePatch, -ENXIO},
        {Case::NoNvm, -EIO}, {Case::BadNvm, -EIO}, {Case::AfterNvm, -ENXIO}, {Case::Good, 0},
    };
    for (const auto &c : cases) {
        scenario = c.test;
        const auto old = mounts, called = boots;
        assert(boot(core) == c.result);
        assert(mounts == old + 1 && mounts == closes);
        assert(boots == called + (scenario != Case::OpenError && scenario != Case::BadMount));
    }
    // Preserve a loan on either a controller error or incomplete success.
    const Case held[] = {Case::HeldPatch, Case::HeldNvm};
    for (Case test : held) {
        scenario = test;
        const size_t n = test == Case::HeldPatch ? sizeof probeBytes : 9084;
        assert(boot(core) == (test == Case::HeldPatch ? -EAGAIN : -EIO));
        const unsigned old = mounts, called = boots;
        assert(boot(core) == -EBUSY);
        firmwarePut(nullptr, probeBytes + 1, n);
        firmwarePut(nullptr, probeBytes, n - 1);
        assert(boot(core) == -EBUSY);
        assert(mounts == old && mounts == closes + 1 && boots == called);
        firmwarePut(nullptr, probeBytes, n);
        assert(mounts == closes);
        firmwarePut(nullptr, probeBytes, n);
        scenario = Case::Good;
        assert(!boot(core) && mounts == closes && mounts == old + 1);
    }
}
#else
static uint8_t addon;
static unsigned releases;
extern "C" int sheng_bt_firmware_read(const char *name, uint8_t **bytes, size_t *length) {
    if (strcmp(name, generic)) return ENOENT;
    *bytes = &addon;
    *length = 1;
    return 0;
}
extern "C" void sheng_bt_firmware_release(uint8_t *data, size_t size) {
    assert(data == &addon && size == 1);
    ++releases;
}
extern "C" int qbt_boot(qbt *core, uint32_t speed, const uint8_t address[6]) {
    assert(core && speed == 3200000 && address);
    const uint8_t *data = nullptr;
    size_t n = 0;
    assert(firmware(nullptr, patch, &data, &n) == -ENOENT);
    assert(!firmware(nullptr, generic, &data, &n));
    firmwarePut(nullptr, data, n);
    return -EAGAIN;
}
static void checkBoot(qbt *core) { assert(boot(core) == -EAGAIN && releases == 1); }
#endif

#if NX729J_WCN
// Compile the real macOS audit dispatch. Only the five CFG words are
// available through a read-only TLMM mapping. No votes, TTY, IRQ or DMA.
#define XNU_TARGET_OS_OSX 1
using wait_result_t = int;
using thread_t = void *;
constexpr int SHENG_WCN_WLAN = 0, KERN_SUCCESS = 0, gIODTPlane = 0;
static uint32_t native_wifi_stats[29], native_wifi_mhi[16];
static uint64_t native_bluetooth_stats[32];
static int native_gpu_addon_stage = 1;
static unsigned requests, owners, btArg, terminated;
static const char *radioArg, *dspArg="0", *coArg="1";
static unsigned liveChecks, stopAt;
static bool linkLive;
extern "C" bool nx_adsp_qup_live(bool admission) {
    ++liveChecks;
    if (stopAt==liveChecks) linkLive=false;
    if (admission) assert(!strcmp(dspArg,"2") && !strcmp(coArg,"1") && !radioArg);
    return linkLive;
}
static bool validNode, radioNode, malformedSpeed, sleepEnabled;
static bool threadFail, hold;
static uint64_t nowNs(void *) { return 0; }
// IOPlatformExpert's command uses the raw OSPtr API. copyProperty and
// fromPath each hand the caller a reference, even on malformed nodes.
static unsigned entries, references;
struct OSObject {
    bool isData;
    void release() { assert(references); --references; }
};
struct OSData : OSObject {
    const char *bytes;
    unsigned length;
    const void *getBytesNoCopy() const { assert(references); return bytes; }
    unsigned getLength() const { assert(references); return length; }
};
struct IORegistryEntry {
    bool radio;
    static IORegistryEntry *fromPath(const char *path, int) {
        static IORegistryEntry wlan{false}, bt{true};
        const bool isBt = !strcmp(path, "/arm-io/bluetooth");
        assert(isBt || !strcmp(path, "/arm-io/wlan"));
        if (!(isBt ? radioNode : validNode)) return nullptr;
        ++entries;
        return isBt ? &bt : &wlan;
    }
    OSObject *copyProperty(const char *name) const {
        static OSData wlan{{true}, "qcom,wcn7850", sizeof "qcom,wcn7850"};
        static OSData bt{{true}, "qcom,wcn7850-bt", sizeof "qcom,wcn7850-bt"};
        static OSData wire{{true}, "\x01\0\0\0", 4}, speed{{true}, "\0\xd4\x30\0", 4};
        static OSObject bad{false};
        ++references;
        if (!strcmp(name, "compatible")) return radio ? &bt : &wlan;
        assert(radio);
        if (!strcmp(name, "transport-encoding")) return &wire;
        assert(!strcmp(name, "transport-speed"));
        return malformedSpeed ? &bad : &speed;
    }
    void release() { assert(entries); --entries; }
};
#define SM8550_UART14_BASE 0x00898000ULL
#define SM8550_UART14_INTID 493u
#define OSDynamicCast(T, input) ((input)->isData ? static_cast<T *>(input) : nullptr)
#include "Transport.inc"
#undef OSDynamicCast
static unsigned sheng_wcn_power_owners() { return owners; }
static void thread_set_thread_name(thread_t, const char *) {}
static thread_t current_thread() { return &requests; }
static void thread_terminate(thread_t);
static bool PE_parse_boot_argn(const char *name, unsigned *out, size_t) {
    assert(!strcmp(name, "bluetooth"));
    *out = btArg;
    return true;
}
static bool PE_parse_boot_arg_str(const char *name, char *out, size_t size) {
    assert(size == 3);
    const char *s = !strcmp(name, "bluetooth") ? radioArg : !strcmp(name, "wifi") ? "5" :
                    !strcmp(name, "adsp") ? dspArg : !strcmp(name,"nx-co") ? coArg :
                    !strcmp(name, "platform-sleep") && !sleepEnabled ? "0" : "1";
    if (!s) return false;
    memcpy(out, s, strlen(s) + 1);
    return true;
}
static int kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *thread) {
    ++requests;
    if (threadFail) return -1;
    *thread = &requests;
    if (!hold) fn(arg, 0);
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t t) { assert(t == &requests); }
constexpr unsigned kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4;
static unsigned ranges, mapped, descReleased, mapReleased, fences;
static bool verifiedAll, unstable;
static unsigned mapFailure, drop;
static uint32_t tlmm[0x5004 / 4];
static uint32_t se[0x778/4], wrapper[0x3d8/4], vote[0x1c/4];
static unsigned clockRanges, clockReleases, clockStep, glitch, clockFail, clockIrq;
static bool clockActive;
static unsigned pinGlitch, ahbGlitch, revokeAt;
static void barrier() {
    ++fences;
    if (unstable) tlmm[0x2000 / 4] ^= 1u << 11;
    if (clockActive && glitch) vote[4]^=glitch;
    if (clockActive && pinGlitch) { tlmm[pinGlitch-1]^=1; pinGlitch=0; }
    if (clockActive && ahbGlitch) wrapper[ahbGlitch/4]^=2;
    if (fences==revokeAt) owners=3;
}
struct IOMemoryMap {
    uintptr_t address;
    size_t length;
    uintptr_t getVirtualAddress() {
        return mapFailure == 3 ? 0 : address + (mapFailure == 4 ? 1 : 0);
    }
    size_t getLength() { return length - (mapFailure == 5 ? 1 : 0); }
    void release() {
        ++mapReleased;
        if (address!=uintptr_t(tlmm)) { ++clockReleases; clockActive=false; }
    }
};
struct IODeviceMemory {
    unsigned index;
    static IODeviceMemory *withRange(uint64_t base, size_t size) {
        static IODeviceMemory memory[4]={{0},{1},{2},{3}};
        unsigned i=0;
        if (base==0xf14c000) { assert(size==sizeof tlmm); clockStep=0; }
        else {
            ++clockRanges; i=++clockStep;
            assert((i==1 && base==0x11e000 && size==sizeof se) ||
                   (i==2 && base==0x123000 && size==sizeof wrapper) ||
                   (i==3 && base==0x152000 && size==sizeof vote));
            if (clockFail==i) return nullptr;
            clockActive=true;
        }
        assert(verifiedAll && mounts == closes && !boots);
        ++ranges;
        return mapFailure == 1 ? nullptr : &memory[i];
    }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
        static IOMemoryMap mapping[]={{uintptr_t(tlmm),sizeof tlmm},{uintptr_t(se),sizeof se},
                                      {uintptr_t(wrapper),sizeof wrapper},{uintptr_t(vote),sizeof vote}};
        ++mapped;
        return mapFailure == 2 ? nullptr : &mapping[index];
    }
    void release() { ++descReleased; }
};
// The full real FAT inventory is tested separately against bluetooth.img.
static NxBtResult testInventory(FatVolume *v, NxBtSha256 hash, uint8_t *scratch,
                                size_t capacity, unsigned *files) {
    if (!verifiedAll) return nx_bt_inventory(v, hash, scratch, capacity, files);
    *files = 46;
    switch (drop) {
    case 1: native_gpu_addon_stage = 0; break;
    case 2: native_wifi_stats[0] = 0; break;
    case 3: native_wifi_stats[15] = 0; break;
    case 4: native_wifi_mhi[0] = 0; break;
    case 5: owners = 3; break;
    }
    return NxBtOk;
}
static unsigned irqCalls, irqBits = 0x60;
static int irqError;
static int armcpu_nx_uart14_irq(uint32_t *flags) {
    assert(flags && owners == 1 && mounts == closes && mapReleased && !entries && !references);
    ++irqCalls;
    *flags = irqBits ^ (clockActive?clockIrq:0);
    return irqError;
}
#define nx_bt_inventory testInventory
#include "Audit.inc"
#undef nx_bt_inventory
static void thread_terminate(thread_t t) {
    assert(t == current_thread() && nxAudit.state == NxBtAudit::Done);
    assert(mounts == closes && descReleased == mapped);
    assert(!entries && !references);
    ++terminated;
}
static void checkAudit() {
    char out[512];
    sheng_bluetooth_probe();
    btArg = 1;
    sheng_bluetooth_probe();
    assert(!requests && (int64_t)native_bluetooth_stats[1] == -ENOTSUP);
    assert(nx_bt_audit_snapshot(out, sizeof out) == -ENOENT);
    radioArg = "1";
    assert(nx_bt_audit_status(out, sizeof out) == -ENOTSUP);
    radioArg = "00";
    assert(nx_bt_audit_status(out, sizeof out) == -ENOTSUP);
    radioArg = "0";
    sleepEnabled = true;
    assert(nx_bt_audit_status(out, sizeof out) == -ENOTSUP && !requests);
    sleepEnabled = false;
    assert(nx_bt_audit_status(out, sizeof out) == -EBUSY);
    radioArg = nullptr;
    native_wifi_stats[0] = 17;
    native_wifi_stats[15] = 0x110717cb;
    native_wifi_mhi[0] = 21;
    assert(nx_bt_audit_status(out, 2) == -EINVAL && !requests);
    hold = true;
    assert(nx_bt_audit_status(out, sizeof out) > 0 && strstr(out, "state=running"));
    assert(nx_bt_audit_status(out, sizeof out) > 0 && requests == 1);
    assert(nx_bt_audit_snapshot(out, 2) == -EOVERFLOW);
    nxBtAudit(nullptr, 0);
    assert(nx_bt_audit_snapshot(out, sizeof out) > 0 && strstr(out, "state=done"));
    assert(nxAudit.error == EBUSY && !mounts && nxAudit.check == -1 && terminated == 1);
    hold = false;
    auto reboot = [&](int error) {
        nxAudit = {};
        unsigned before = requests, exited = terminated;
        assert(nx_bt_audit_status(out, sizeof out) > 0 && strstr(out, "state=done"));
        assert(nx_bt_audit_status(out, sizeof out) > 0 && nxAudit.error == error);
        assert(requests == before + 1 && terminated == exited + (threadFail ? 0u : 1u));
    };
    threadFail = true;
    reboot(EAGAIN);
    threadFail = false;
    owners = 1;
    reboot(ENODEV);
    validNode = true;
    radioNode = malformedSpeed = true;
    reboot(ENODEV);
    assert(!mounts && !nxAudit.source);
    malformedSpeed = false;
    scenario = Case::OpenError;
    reboot(ENOMEM);
    assert(nxAudit.source == nx_bt::Transport::Adt);
    radioNode = false;
    assert(mounts == 1 && closes == 1);
    scenario = Case::Good;
    reboot(EIO); // Fixture deliberately omits several aliases.
    assert(nxAudit.source == nx_bt::Transport::Board);
    assert(mounts == 2 && closes == 2 && !boots && nxAudit.files == 1 && nxAudit.check == NxBtReadError);
    assert(mounted.read == unused && !mounted.context);
    NxBtBudget budget{unused, nullptr, 1, 0, false};
    assert(NxBtBudget::limited(&budget, 0, out, 1) == EIO && budget.expired);
    budget = {unused, nullptr, 0, 1, false};
    assert(NxBtBudget::limited(&budget, 0, out, 1) == EIO && budget.expired);
    assert(!ranges && !fences && strstr(out, "pins=skipped"));
    verifiedAll = true;
    // A state change during UFS verification prevents any pin mapping.
    for (drop = 1; drop <= 5; ++drop) {
        reboot(0);
        assert(strstr(out, "pins=skipped") && !ranges && !fences);
        native_gpu_addon_stage = 1;
        native_wifi_stats[0] = 17;
        native_wifi_stats[15] = 0x110717cb;
        native_wifi_mhi[0] = 21;
        owners = 1;
    }
    drop = 0;
    for (mapFailure = 1; mapFailure <= 5; ++mapFailure) {
        reboot(0);
        assert(strstr(out, "pins=unmapped") && !strstr(out, "cfg76="));
    }
    assert(ranges == 5 && mapped == 4 && descReleased == 4 && mapReleased == 3 && !fences);
    mapFailure = 0;
    for (auto &v : tlmm) v = UINT32_MAX; // Includes every IO word and WLAN_EN.
    reboot(0);
    assert(strstr(out, "pins=invalid") && !strstr(out, "cfg76="));
    tlmm[0] = 0x801;
    tlmm[0x1000 / 4] = 0x1805;
    tlmm[0x2000 / 4] = 0x7;
    tlmm[0x3000 / 4] = 0x80000004;
    tlmm[0x5000 / 4] = 0x1000;
    unstable = true;
    reboot(0);
    assert(strstr(out, "pins=changed") && !strstr(out, "cfg76="));
    assert(!irqCalls && strstr(out, "irq493=na"));
    unstable = false;
    tlmm[0x2000 / 4] = 0x7;
    uint32_t original[sizeof tlmm / sizeof *tlmm];
    memcpy(original, tlmm, sizeof tlmm);
    reboot(0);
    assert(strstr(out, "pins=stable cfg76=00000801 cfg77=00001805 cfg78=00000007 cfg79=80000004"
                       " cfg81=00001000 egpio=01 claimed=02 unknown=18"));
    assert(ranges == 8 && mapped == 7 && mapReleased == 6 && fences == 3);
    assert(nx_bt_audit_snapshot(out, 128) == -EOVERFLOW && !out[0]);
    assert(nx_bt_audit_snapshot(out, 256) > 0 && ranges == 8 && fences == 3);
    assert(irqCalls == 1 && strstr(out, "irq493=60"));
    irqError = -2;
    reboot(0);
    assert(irqCalls == 2 && strstr(out, "irq493=na"));
    irqError = 0; irqBits = 0x80;
    reboot(0);
    assert(irqCalls == 3 && strstr(out, "irq493=na"));
    irqBits = 0x27;
    reboot(0);
    assert(irqCalls == 4 && strstr(out, "irq493=27"));
    assert(!memcmp(original, tlmm, sizeof tlmm));
    assert(!clockRanges && strstr(out,"gcc=skipped"));
    memset(tlmm,0,sizeof tlmm);
    for (unsigned i=0;i<4;++i) tlmm[i*1024]=uartPinConfig(i+76,true);
    irqBits=0x60;
    vote[4]=0x40f; vote[6]=1;
    se[0x764/4]=0x2601; se[0x768/4]=384;
    se[0x76c/4]=~(15625u-384u)&65535; se[0x770/4]=~15625u&65535;
    se[1]=0x80000000;
    for (unsigned i=1;i<=3;++i) {
        clockFail=i;
        const auto before=clockReleases;
        reboot(0);
        assert(strstr(out,"gcc=unmapped") && clockReleases==before+i-1 && !clockActive);
    }
    clockFail=0;
    reboot(0);
    assert(strstr(out,"gcc=stable votes=40f off=010 pll=1 dfs=0 update=0 source=7372800 cfg=002601 hwcg=0"));
    assert(nxAudit.clocks.matchesInitial() && !clockActive);
    se[0x764/4]=0x102601;
    reboot(0);
    assert(strstr(out,"source=0 cfg=102601") && !nxAudit.clocks.matchesInitial());
    se[0x764/4]=0x2601;
    reboot(0);
    const auto readsBefore=clockRanges;
    assert(nx_bt_audit_snapshot(out,sizeof out)>0 && readsBefore==clockRanges);
    assert(nx_bt_audit_snapshot(out,256)==-EOVERFLOW && !out[0]);
    glitch=1u<<4;
    reboot(0);
    assert(strstr(out,"gcc=changed") && !strstr(out,"votes=") && !nxAudit.clocks.matchesInitial());
    glitch=1u<<15; vote[4]=0x40f;
    reboot(0);
    assert(nxAudit.clocks.matchesInitial()); // unrelated client's gate
    glitch=0; clockIrq=4;
    reboot(0);
    assert(strstr(out,"gcc=changed") && !nxAudit.clocks.matchesInitial());
    clockIrq=0;
    se[0x774/4]=1;
    reboot(0);
    assert(strstr(out,"dfs=1 update=0 source=0") && !nxAudit.clocks.matchesInitial());
    se[0x774/4]=0;
    se[0x768/4]=64; se[0x76c/4]=~(375u-64u)&65535; se[0x770/4]=~375u&65535;
    reboot(0);
    assert(strstr(out,"source=51200000") && !nxAudit.clocks.matchesInitial());
    se[0x760/4]=UINT32_MAX;
    reboot(0);
    assert(strstr(out,"gcc=invalid") && !strstr(out,"source=") && !clockActive);
    // 9def95e observed these exact pin, IRQ, branch and AP vote fields.
    // The masked CFG and AHB controls are synthetic: they were absent
    // from the original record. Do not infer ownership from this state.
    constexpr unsigned offsets[]={0,0x1000,0x2000,0x3000,0x5000};
    constexpr unsigned rest[]={1,1,3,1,1};
    for (unsigned i=0;i<5;++i) tlmm[offsets[i]/4]=rest[i];
    vote[4]=0;
    se[0x760/4]=0;
    se[0x754/4]=0x80000000;
    se[0x764/4]=0;
    wrapper[0x3d0/4]=0x80000000;
    reboot(0);
    assert(strstr(out,"pins=stable cfg76=00000001 cfg77=00000001 cfg78=00000003 cfg79=00000001"
                      " cfg81=00000001 egpio=00 claimed=00 unknown=00 irq493=60"
                      " gcc=stable votes=000 off=412 pll=1 dfs=0 update=0 source=19200000 cfg=000000 hwcg=0"));
    assert(!nxAudit.clocks.matchesInitial());
    se[0x764/4]=1; // TCXO bypass, stale M/N/D must not select 51.2 MHz
    for (unsigned bits=0;bits<4;++bits) {
        wrapper[0x3d0/4]=0x80000000|((bits&1)<<1);
        wrapper[0x3cc/4]=bits&2;
        reboot(0);
        assert(strstr(out,"off=412 pll=1 dfs=0 update=0 source=19200000 cfg=000001 hwcg="));
        assert(nxAudit.clocks.hwcg==bits && !nxAudit.clocks.matchesInitial());
    }
    for (unsigned i=0;i<2;++i) {
        const unsigned index=(i?0x760:0x774)/4;
        se[index]=1;
        reboot(0);
        assert(strstr(out,"source=0 cfg=000001 hwcg=3"));
        se[index]=0;
        ahbGlitch=i?0x3cc:0x3d0;
        reboot(0);
        assert(strstr(out,"gcc=changed") && !strstr(out,"hwcg="));
        wrapper[ahbGlitch/4]^=2;
        ahbGlitch=0;
    }
    se[0x764/4]=0x100001;
    reboot(0);
    assert(strstr(out,"source=19200000 cfg=100001 hwcg=3") && !nxAudit.clocks.matchesInitial());
    // Captured on d0eb069. A nominal crystal frequency is not a UART grant.
    se[0x764/4]=0x100000;
    wrapper[0x3cc/4]=0;
    reboot(0);
    assert(strstr(out,"votes=000 off=412 pll=1 dfs=0 update=0 source=19200000 cfg=100000 hwcg=1"));
    assert(!nxAudit.clocks.matchesInitial());
    for (unsigned offset:offsets) {
        pinGlitch=1+offset/4;
        reboot(0);
        assert(strstr(out,"pins=changed irq493=na gcc=skipped") && !strstr(out,"cfg76="));
        tlmm[offset/4]^=1;
    }
    // Withdraw WLAN ownership at each midpoint (TLMM, GCC, TLMM).
    for (unsigned i=1;i<=3;++i) {
        revokeAt=fences+i;
        const unsigned before=clockRanges;
        reboot(0);
        assert(owners==3 && fences==revokeAt && !clockActive && !strstr(out,"source="));
        assert(clockRanges==before+(i==1?0:3));
        if (i==2) assert(strstr(out,"irq493=60 gcc=changed"));
        else assert(strstr(out,"pins=changed irq493=na gcc=skipped"));
        owners=1;
    }
    revokeAt=0;
    assert(clockReleases+3==clockRanges); // three failed opens above
    assert(!liveChecks && !nx_bt_qup_ready());
    nxAudit = {};
    const unsigned beforeRequest=requests;
    dspArg="02";
    assert(nx_bt_audit_status(out,sizeof out)==-ENOTSUP);
    dspArg="2"; coArg="0";
    assert(nx_bt_audit_status(out,sizeof out)==-ENOTSUP);
    coArg="1"; radioArg="0";
    assert(nx_bt_audit_status(out,sizeof out)==-ENOTSUP);
    radioArg=nullptr;
    assert(!liveChecks && nx_bt_audit_status(out,sizeof out)==-EBUSY);
    assert(requests==beforeRequest && nxAudit.state==NxBtAudit::Idle);
    linkLive=true; liveChecks=0;
    se[0x764/4]=0;
    reboot(0);
    const unsigned allChecks=liveChecks;
    assert(allChecks>10 && nxAudit.staged && strstr(out,"irq493=60 gcc=stable"));
    assert(nx_bt_qup_ready());
    nxAudit.clocks.votes|=1u<<10;
    assert(!nx_bt_qup_ready());
    nxAudit.clocks.votes=0;
    linkLive=false;
    assert(!nx_bt_qup_ready());
    for (unsigned fault=2;fault<=allChecks;++fault) {
        stopAt=fault; liveChecks=0; linkLive=true;
        reboot(EBUSY);
        assert(!linkLive && strstr(out,"pins=skipped irq493=na gcc=skipped") && !clockActive);
    }
    dspArg="0"; stopAt=0;
    reboot(0);
    for (unsigned change = 0; change <= 5; ++change) {
        NxBtPins pins{};
        unsigned calls = 0;
        pins.sample([&](unsigned gpio) {
            const unsigned index = calls++ % 5;
            assert(gpio == (index < 4 ? 76 + index : 81));
            return 0x1800u ^ (calls > 5 && index == change ? 1u << 12 : 0u);
        });
        assert(calls == 10);
        if (change < 5) assert(pins.state == NxBtPins::Changed && !pins.claimed);
        else assert(pins.state == NxBtPins::Stable && pins.claimed == 31);
    }
    for (unsigned share = 0; share < 4; ++share) {
        for (unsigned pull = 0; pull < 4; ++pull) {
            for (unsigned strong = 0; strong < 2; ++strong) {
                const uint32_t config = (share << 11) | (strong << 13) | pull;
                NxBtPins pins{};
                pins.sample([&](unsigned) { return config; });
                assert(pins.state == NxBtPins::Stable);
                for (const auto word : pins.cfg) assert(word == config);
                const bool invalid = share == 2 || (strong && pull != 3);
                assert(pins.unknown == (invalid ? 31u : 0u));
                assert(pins.claimed == (!invalid && share == 3 ? 31u : 0u));
                assert(pins.egpio == (!invalid && share == 1 ? 31u : 0u));
            }
        }
    }
}
#endif

#if NX729J_WCN
#include "nx729j_bt_fifo.inc"
#endif
int main() {
#if NX729J_WCN
    fifoTests();
    checkAudit();
    using T = nx_bt::Transport;
    const T::Data wlan{"qcom,wcn7850", sizeof "qcom,wcn7850"};
    const T::Data compat{"qcom,wcn7850-bt", sizeof "qcom,wcn7850-bt"};
    const T::Data wire{"\x01\0\0\0", 4}, speed{"\0\xd4\x30\0", 4};
    assert(T::resolve(wlan, false, {}, {}, {}) == T::Board);
    assert(T::resolve(wlan, true, compat, wire, speed) == T::Adt);
    assert(T::resolve(wlan, true, {}, {}, {}) == T::Invalid);
    assert(T::resolve({}, false, {}, {}, {}) == T::Invalid);
    assert(T::resolve({wlan.bytes, wlan.size - 1}, false, {}, {}, {}) == T::Invalid);
    assert(T::resolve(compat, false, {}, {}, {}) == T::Invalid);
    assert(T::resolve(wlan, true, wlan, wire, speed) == T::Invalid);
    assert(T::resolve(wlan, true, compat, {wire.bytes, 3}, speed) == T::Invalid);
    assert(T::resolve(wlan, true, compat, wire, wire) == T::Invalid);
    const unsigned inactive[] = {0, 1, 3, 1}, active[] = {4, 5, 7, 4};
#else
    const unsigned inactive[] = {1, 1, 3, 3}, active[] = {5, 5, 7, 7};
#endif
    for (unsigned i = 0; i < 4; ++i) {
        assert(uartPinConfig(76 + i, false) == inactive[i]);
        assert(uartPinConfig(76 + i, true) == active[i]);
    }
    static uint8_t scratch[220428];
    FatVolume fat{};
    fat.read = unused;
    qbt core{};
    const qbt_info initial{1, 0, 3200000, 0x19, 0x40170200, 0x0200, 0x43fb, {}};
    nx_bt::Session session;
    qbt_platform ops{};
    ops.context = &session;
    ops.firmware_get = nx_bt::Session::get;
    ops.firmware_put = nx_bt::Session::put;
    auto begin = [&] {
        core.info = initial;
        assert(session.begin(&core, &fat, digest, scratch, sizeof scratch));
        assert(session.failure() == NxBtOk && !session.failurePart());
    };
    auto reject = [&](const char *name, bool opened = false) {
        const uint8_t *data = scratch;
        size_t length = 123;
        unsigned before = opens;
        assert(ops.firmware_get(ops.context, name, &data, &length) < 0);
        assert(!data && !length && opens == before + unsigned(opened));
    };
    auto accept = [&](const char *name, size_t expected, bool release = true) {
        const uint8_t *data = nullptr;
        size_t length = 0;
        assert(!ops.firmware_get(ops.context, name, &data, &length));
        assert(data == scratch && length == expected);
        if (release) ops.firmware_put(ops.context, data, length);
    };
    reject(patch);
    assert(!session.begin(nullptr, &fat, digest, scratch, sizeof scratch));
    assert(!session.begin(&core, &fat, nullptr, scratch, sizeof scratch));
    core.info = initial;
    assert(session.begin(&core, &fat, digest, scratch, sizeof scratch - 1));
    reject(patch);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    assert(!session.begin(&core, &fat, digest, scratch, sizeof scratch));
    reject(nvm);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    accept(nvm, 9084);
    assert(session.end());
    reject(nvm);
    begin();
    accept(patch, sizeof scratch);
    accept(wide, 9153);
    assert(session.end());

    const char *wrong[] = {nullptr, "", nvm, generic, "qca/hmtbtfw10.tlv", "qca/HMTBTFW20.TLV",
                           "image/hmtbtfw20.tlv", "qca/hmtbtfw20.tlv.bin", "qca/../qca/hmtbtfw20.tlv"};
    for (const char *name : wrong) {
        begin();
        reject(name);
        reject(patch);
        assert(!session.end());
    }
    const char *aliases[] = {nullptr, patch, generic, "qca/hmtnv20.b", "qca/hmtnv20.b1",
        "qca/hmtnv20.b014", "qca/hmtnv20.b0104", "qca/hmtnv20.b14.bin", "qca/hmtnv20.b1E",
        "qca/hmtnv20.b15", "qca/hmtnv20.b00", "qca/hmtnv20.bffff", "qca/hmtnv20.b14/..",
        "qca/hmtnv10.b14", "qca/hmtnv20.b+14", "qca/hmtnv20.b0x14"};
    for (const char *name : aliases) {
        begin();
        accept(patch, sizeof scratch);
        reject(name);
        reject(nvm);
        assert(!session.end());
    }
    // A valid board ID with no file, and an integrity failure. Linux can
    // retry a default .bin after either error. Neither may open a second file.
    const bool faults[] = {false, true};
    for (bool bad : faults) {
        begin();
        accept(patch, sizeof scratch);
        damaged = bad;
        reject(bad ? nvm : "qca/hmtnv20.b1e", true);
        damaged = false;
        reject(generic);
        reject(nvm);
        assert(!session.end());
        assert(session.failurePart() == NxBtNvm);
        assert(session.failure() == (bad ? NxBtBadDigest : NxBtReadError));
    }
    for (unsigned i = 0; i < 6; ++i) {
        begin();
        if (i == 5) accept(patch, sizeof scratch);
        switch (i) {
        case 0: core.info.product |= 0x10000; break;
        case 1: core.info.soc = 0x40210200; break;
        case 2: core.info.rom = 0x0210; break;
        case 3: core.info.state = 2; break;
        case 4: core.info.error = -1; break;
        case 5: core.info.patch++; break;
        }
        reject(i == 5 ? nvm : patch);
        assert(!session.end());
    }
    // A loan blocks another request and prevents reusing the scratch on
    // another boot, including after an invalid release.
    begin();
    accept(patch, sizeof scratch, false);
    reject(nvm);
    ops.firmware_put(ops.context, scratch + 1, sizeof scratch);
    ops.firmware_put(ops.context, scratch, sizeof scratch - 1);
    assert(!session.end());
    assert(!session.begin(&core, &fat, digest, scratch, sizeof scratch));
    ops.firmware_put(ops.context, scratch, sizeof scratch);
    reject(nvm);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    assert(!session.end());
    begin();
    reject(nvm);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    accept(nvm, 9084);
    reject(wide);
    assert(!session.end());
    core.info = initial;
    checkBoot(&core);
}
