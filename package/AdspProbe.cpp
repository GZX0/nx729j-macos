// SPDX-License-Identifier: BSD-2-Clause-Patent
// The audio DSP (ADSP, LPASS) of the sheng board: boot argument adsp=1 surveys what the boot stages left (SMEM partition and items,
// the DSP's SMP2P state, the AOSS mailbox and the RSC) and writes nothing; adsp=2 starts the DSP and brings up
// GLINK so the battery manager (PMIC GLINK) and the audio services (GPR) can talk to it.
// NX729J alone also accepts adsp=3 for the survey plus read-only firmware and cmd-db checks.
//
// Sheng devicetree facts (NX729J carveouts in NxAdspLayout.h): PAS id 1 for adsp.mbn in adspslpi 0x9ea00000 + 0x4680000 and id 36 for
// adsp_dtb.mbn in q6-adsp-dtb 0x9e980000 + 0x80000; proxy power domains lcx and lmx (RPMh ARC lcx.lvl, lmx.lvl) and the AOSS load_state
// "adsp"; SMEM 0x81d00000 + 0x200000 with TCSR mutex 3 (0x1f40000, stride 0x1000); SMP2P items 443 (in) and 429 (out), remote pid 2,
// entries "master-kernel" (bit 0 stop) and "slave-kernel" (fatal 0, ready 1, handover 2, stop ack 3); IPCC 0x408000 (SPI 229): LPASS
// client 3 with signal 0 GLINK and 2 SMP2P, AOP client 0 signal 0; GLINK items 478 (descriptor), 479 (our FIFO), 480 (the DSP's FIFO);
// AOSS message RAM 0xc300000 + 0x400; apps RSC DRV 2 at 0x17a20000 with TCS block at +0xd00 and its interrupt SPI 5; cmd-db 0x81c60000.
//
// Design: one kernel thread owns every step and all protocol state. Interrupt handlers only acknowledge their hardware, record which
// doorbell rang and wake the thread; the thread waits on that event with a deadline for each step (QMP 1 s per phase, RPMh 100 ms, DSP
// ready 5 s) and then sleeps until the next doorbell or client send. Nothing spins on a register in a loop, and no lock is held across a
// wait. Clients (ShengAdsp.h) register channels and queue sends from any thread; their callbacks run on this thread.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <pexpert/pexpert.h>
#if defined(NX729J_ADSP) && NX729J_ADSP
#include "NxAdspLayout.h"
#include "NxAdspPlan.h"
#include "NxAdspBandwidth.h"
#include "NxAdspRequests.h"
#include "NxIoPlan.h"
#include "NxAdspAudit.h"
#include "NxAdspActivity.h"
#include "NxSocInfo.h"
#include "NxPdc3.h"
#include "NxAdspOnline.h"
#include "NxBatterySession.h"
#include "NxBatteryState.h"
#include "NxWcnRails.h"  // pure cmd-db entry validation, no WLAN state
extern "C" QcomQrtr *sheng_qrtr_handle(void);
extern "C" void nx_battery_channel_registered(void);
extern "C" bool nx_touch_supply_ready(void);
extern "C" volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
static bool nxAuditAwake() {
    return &sheng_system_sleeping && !__atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE);
}
extern "C" int nx_wifi_adsp_claim(nx_wcn::Drv2Handoff *);
extern "C" int nx_battery_request(int);
extern "C" int nx_ipcc_claim(int);
extern "C" int nx_pdc_parent(int);
extern "C" int nx_pdc_pin(int);
extern "C" int nx_pdc_enable(int);
extern "C" int nx_adsp_start(int);
extern "C" int nx_glink_start(int);
extern "C" int nx_ucsi_start(int);
#endif
extern "C" {
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "ShengScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "ShengAdsp.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
void sheng_qrtr_start(void);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
}

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
#if defined(NX729J_ADSP) && NX729J_ADSP
extern "C" int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
extern "C" int armcpu_nx_adsp_irq(uint32_t, uint32_t *, uint64_t *);
extern "C" int armcpu_nx_adsp_reserve(uint32_t, void (*)(void *));
extern "C" int armcpu_nx_adsp_enable(uint32_t, void (*)(void *), uint32_t *);
extern "C" int armcpu_nx_rsc_rearm(void (*)(void *), uint32_t);
extern "C" int armcpu_nx_ipcc_receipt(void (*)(void *), int (*)(void *, bool), void *, uint32_t (*)[5]);
#endif
// [0] stage (see Stage; negative: the step that failed), [1] last error, [2] IPCC interrupts, [3] the DSP's slave-kernel bits (-1 no
// item), [4] items (bit 0 SMP2P in 443, 1 out 429, 2 GLINK 478, 3 479, 4 480, 8 our partition, 9 global partition), [5] QMP state | AOSS
// link bits << 8, [6] RSC DRV id, [7] adsp.mbn KiB, [8] ms from the start call to "ready", [9] GLINK messages in, [10] out, [11] channels
// up (bit per client) | version agreed << 14 | link broken << 15, [12] channel opens nobody serves, [13] last SCM x0, [14] its x1,
// [15] votes: lcx index | lmx index << 8 | RSC done interrupts << 16
extern "C" {volatile int32_t native_adsp_stats[16]; char native_adsp_text[96];}
#if defined(NX729J_ADSP) && NX729J_ADSP
// One read-only snapshot of TCS1. -1 unavailable, bits 0..2 idle, commands enabled, IRQ pending.
extern "C" {int32_t nx_rsc_sample = -1;}
// First failed TCS1 transaction, published once by the ADSP worker.
extern "C" {uint32_t nx_rsc_failure[9];}
// [0] 0 off, 1 running, 2 complete, or first failure (-1 DTB, -2 DSP,
// -3 database copy, -4 LCX, -5 LMX). [1] first error. [2..3] page-rounded
// image spans in KiB. [4..5] maximum ARC indices. -1 means unavailable.
// The survey reports independently in native_adsp_stats, even on failure.
extern "C" {int32_t nx_adsp_preflight[6] = {0, 0, -1, -1, -1, -1};}
#endif

namespace {
enum Stage {
    StMapped = 1, StSurveyed = 2, StFirmware = 3, StSmp2p = 4, StDoorbells = 5, StLoadState = 6, StRails = 7, StDtb = 8, StLoaded = 9,
    StStarted = 10, StReady = 11, StGlink = 12, StChannel = 13,
};
constexpr uint64_t kSmem = 0x81d00000, kSmemSize = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000, kIpcc = 0x408000, kAoss = 0xc300000;
constexpr uint64_t kRscDrv = 0x17a20000, kRscTcs = 0xd00, kCmdDb = 0x81c60000, kCmdDbSize = 0x20000;
#if defined(NX729J_ADSP) && NX729J_ADSP
constexpr uint64_t kAdspBase = nx_adsp::dsp.base, kAdspSize = nx_adsp::dsp.size;
constexpr uint64_t kDtbBase = nx_adsp::dtb.base, kDtbSize = nx_adsp::dtb.size;
#else
constexpr uint64_t kAdspBase = 0x9ea00000, kAdspSize = 0x4680000, kDtbBase = 0x9e980000, kDtbSize = 0x80000;
#endif
constexpr uint32_t kPasAdsp = 1, kPasDtb = 36, kRemotePid = 2, kItemIn = 443, kItemOut = 429, kItemCrash = 423;
constexpr uint32_t kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480, kGlinkFifo = 0x4000;
constexpr uint32_t kSpiIpcc = 229, kSpiRsc = 5;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2;
constexpr uint32_t kEvSmp2p = 1, kEvGlink = 2, kEvAop = 4, kEvRsc = 8, kEvSend = 16;
constexpr unsigned kClients = 5, kQueue = 8;

struct Window {IOMemoryMap *map; volatile uint8_t *va;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    const uint64_t granule = PAGE_SIZE;
    const uint64_t offset = base & (granule - 1u);
    const uint64_t span = (size + offset + granule - 1u) & ~(granule - 1u);
    IODeviceMemory *memory = IODeviceMemory::withRange(base - offset, span);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    const auto va = w.map ? w.map->getVirtualAddress() : 0;
    if (!va || w.map->getLength() < size + offset) {
        if (w.map) w.map->release();
        w = {};
        return false;
    }
    w.va = reinterpret_cast<volatile uint8_t *>(va + offset);
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory");}
void fail(int step, int error) {native_adsp_stats[1] = error; native_adsp_stats[0] = -step;}
#if defined(NX729J_ADSP) && NX729J_ADSP
// The first error can occur after handover, including during a client poll.
// Remember what was actually acquired independently of that error's stage.
int nxCompleted;
void stage(int value) {nxCompleted = value; native_adsp_stats[0] = value;}
#else
void stage(int value) {native_adsp_stats[0] = value;}
#endif
void note(const char *prefix, const char *text) {
    size_t at = 0;
    for (; prefix[at] && at < sizeof native_adsp_text - 1; ++at) native_adsp_text[at] = prefix[at];
    for (size_t i = 0; text[i] && at < sizeof native_adsp_text - 1; ++i) native_adsp_text[at++] = text[i];
    native_adsp_text[at] = 0;
}

Window gSmemW, gMutex, gIpcc, gAoss, gRsc;
QcomSmem gSmem;
QcomSmemPartition gPart;
QcomSmp2p gP2p;
int gStopEntry = -1;
QcomQmp gQmp;
QcomGlink gGlink;
#if defined(NX729J_ADSP) && NX729J_ADSP
// Owned exclusively by the ADSP thread, including GLINK callbacks.
nx_battery::Session gNxBattery{};
// Published once and retained for the lifetime of the kernel, including
// after a failed start. No GLINK, PMIC, or IOKit calls with the lock held.
IOLock *nxBatteryLock;
nx_battery::Reading nxBatteryReading{};
nx_alt::Sample nxAltReading{};
uint64_t nxBatteryClock();
int nxSensorSendNow(const uint8_t *, uint32_t);
void wake(uint32_t);
bool nxStagedBoot();
void nxStagedResult(bool success);
} // namespace
// The BSD controls and the port sampler resolve these C exports.
#include "NxUcsiBridge.inc"
namespace {
static_assert(nx_battery::Sample::Expired == 8 && nx_battery::Sample::Stopped == 9, "battery phase ABI");
static_assert(nx_battery::Reading::maxAgeMs == nx_battery::Sample::validityMs, "battery lifetime");
void nxStoreBattery(const nx_battery::Reading &value) {
    IOLock *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    nxBatteryReading = value;
    if (value.phase == nx_battery::Sample::Stopped || value.phase == nx_battery::Sample::Expired)
        nxCycles={};
    nxBatteryReading.cycles=nxCycles.value;
    if (value.phase == nx_battery::Sample::Stopped) {
        nxAltReading = {};
        nxPanView = {};
        nxPanPending = false;
        nxPortPending = false;
        nxPortDiagnostic = false;
        nxPortView = {};
        nxInputPending = false;
        nxInputView = {};
        nxPowerPending = 0;
        nxPowerView = {};
        nxDomainPending=0;
        nxDomainView.invalidate();
        nxSensorsPending = false;
        nxSensorsView = {};
        nxTrialWithdraw();
    }
    IOLockUnlock(lock);
}
uint64_t nxBatteryClock() {
    // A synchronized PMIC reading and its USB/SSC deadlines age while
    // suspended too. Use one time base for the worker and all readers.
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns / 1000000;
}
void nxBatteryStopped() { nxStoreBattery({nx_battery::Sample::Stopped}); }
#endif
bool gGlinkStarted;
QcomRscLayout gLayout;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone;

// ---- clients ----
struct Message {uint32_t length; uint8_t data[SHENG_ADSP_MAX_MESSAGE];};
}  // namespace
extern "C" {volatile int32_t native_adsp_audio[8];}
struct ShengAdspChannel {
    char name[QCOM_GLINK_NAME];
    uint32_t intent_size, intent_count;
    int initiator;
    ShengAdspClient client;
    void *context;
    uint8_t *storage;
    QcomGlinkChannel *glink;
    Message *queue;  // kQueue slots
    uint32_t head, count;
};
namespace {
ShengAdspChannel gClients[kClients];
uint32_t gClientCount;
IOLock *gClientLock;

// Published clients never move. Only the worker installs glink pointers,
// while the queue lengths can also change on an external sender thread.
unsigned registeredClients() { return __atomic_load_n(&gClientCount, __ATOMIC_ACQUIRE); }
bool pendingClients() {
    if (!gClientLock) return false;
    bool pending = false;
    IOLockLock(gClientLock);
    for (unsigned i = 0; i < gClientCount; ++i) pending |= gClients[i].count != 0;
    IOLockUnlock(gClientLock);
    return pending;
}

void wake(uint32_t bits) {
    __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}

#if defined(NX729J_ADSP) && NX729J_ADSP
// ---- NX729J watchdog route, thread context only ----
// Never reprogram a PDC trigger or clear a pending edge to pass admission.
// Only a separately verified PDC enable can transfer both masked owners
// to the staged worker. The original nxbat_start interface cannot do so.
// Linux qcom-pdc.c warns that changing the type can itself create an IRQ.
static unsigned nxStagedState;
static bool nxStagedClaim;
// Latched by the single successful administrator claim, before launch.
// Never inferred from boot arguments, the battery path or a cached read.
static bool nxAdaptiveClaim;
bool nxStagedBoot() { return __atomic_load_n(&nxStagedClaim, __ATOMIC_ACQUIRE); }
void nxStagedResult(bool success) {
    if (!nxStagedBoot()) return;
    if (!success) {
        __atomic_store_n(&nxStagedState, 4u, __ATOMIC_RELEASE);
        return;
    }
    unsigned pending = 2;
    (void)__atomic_compare_exchange_n(&nxStagedState, &pending, 3u, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
struct NxPdcSample {
    nx_adsp::Pdc6 pin{};
    uint32_t version = 0, config = UINT32_MAX;
    int level = -1;
    bool reset = false;
    // Diagnostic labels only. A partial sample always returns -EIO and
    // cannot be used by nxCheckIrqs to admit the ADSP worker.
    const char *error = nullptr, *spiError = nullptr;
    // Internal comparison only. Never export unrelated interrupt bits.
    uint32_t bank = UINT32_MAX, spiWord = UINT32_MAX;
    bool spiRead = false;
};
// Keep all three IRQ reads under the same constraints as the two
// MMIO windows. The owner must reject an interrupted observation.
template<class Ready>
bool nxScanIrqs(nx_adsp::IrqSurvey &survey, Ready ready, unsigned *failed = nullptr) {
    return survey.scan([&](uint32_t id, uint32_t *flags, uint64_t *route) -> int {
        const int rc = ready() ? armcpu_nx_adsp_irq(id, flags, route) : -EBUSY;
        if (failed && (rc || (*flags & ~127u) || *route == UINT64_MAX)) *failed = id;
        return rc;
    }) && ready();
}
template<class Ready>
int nxReadPdc6(NxPdcSample &out, bool audit, Ready ready) {
    using Pin = nx_adsp::Pdc6;
    struct Mapping {
        Window w{};
        ~Mapping() { unmap(w); }
    };
    out = {};
    if (!ready()) return -EBUSY;
    Mapping pdc{};
    if (!mapWindow(pdc.w, 0xb220000, 0x2000, kIOMapInhibitCache | kIOMapReadOnly)) {
        if (audit) out.error = "pdc_map";
        return ready() ? -EIO : -EBUSY;
    }
    auto read = [&](const Window &w, uint32_t offset, uint32_t &value) {
        if (!ready()) return false;
        value = rd(w, offset);
        return ready();
    };
    uint32_t ver = 0, cfg = 0, bank = 0, verify = 0;
    if (!read(pdc.w, Pin::versionOffset, ver)) return -EBUSY;
    if (ver == UINT32_MAX && audit) {
        if (!read(pdc.w, Pin::versionOffset, verify) || verify != ver) return -EBUSY;
        out.error = "version_ones";
        return -EIO;
    }
    if (ver >> 16 != 3) return -ENOTSUP;
    // The board's second SPI window was verified on 3.0.0 only.
    // Keep unverified 3.0 revisions observable but never treat them
    // as a different controller that needs no SPI path check.
    if (!audit && (ver & ~0xffu)==nx_adsp::Pdc3::version && ver!=nx_adsp::Pdc3::version)
        return -ENOTSUP;
    const bool legacy = ver < Pin::perPinEnable;
    if (!read(pdc.w, Pin::configOffset, cfg) ||
        (legacy && !read(pdc.w, Pin::bankOffset, bank))) return -EBUSY;
    // The A17 DT explicitly exposes an MMIO SPI config word for PDC v3.0.
    // No SCM fallback or mutation. A normal blocked preflight needs no
    // second mapping. A manual audit can also check the reset state.
    const auto pin = Pin::decode(ver, cfg, bank);
    const bool checkSpi = ver == nx_adsp::Pdc3::version && pin.trigger >= 0 && pin.enabled >= 0 &&
                          (audit || (cfg == nx_adsp::Pdc3::rising && (bank & nx_adsp::Pdc3::bit)));
    int level = -1;
    const char *spiError = nullptr;
    uint32_t spiWord = UINT32_MAX;
    bool spiRead = false;
    if (checkSpi) {
        Mapping mode{};
        if (!ready()) return -EBUSY;
        if (!mapWindow(mode.w, Pin::spiBase, Pin::spiBytes, kIOMapInhibitCache | kIOMapReadOnly)) {
            spiError = "map";
        } else {
            uint32_t first = 0, second = 0;
            if (!read(mode.w, Pin::spiOffset, first) ||
                !read(mode.w, Pin::spiOffset, second) || first != second) return -EBUSY;
            level = Pin::spiLevel(first);
            spiWord = first;
            spiRead = true;
            if (level < 0) spiError = "ones";
        }
        if (spiError && !audit) return -EIO;
    }
    // An unavailable SPI word never implies edge or level. Keep the
    // independently stable pin fields for an explicit observation only.
    if (!read(pdc.w, Pin::versionOffset, verify) || verify != ver ||
        !read(pdc.w, Pin::configOffset, verify) || verify != cfg ||
        (legacy && (!read(pdc.w, Pin::bankOffset, verify) || verify != bank))) return -EBUSY;
    if (pin.trigger < 0 || pin.enabled < 0) {
        if (audit) out.error = cfg == UINT32_MAX ? "config_ones" :
                               bank == UINT32_MAX ? "bank_ones" : "reserved";
        return -EIO;
    }
    out = {pin, ver, cfg, level, !spiError && nx_adsp::Pdc3::candidate(ver, cfg, bank), nullptr, spiError};
    out.bank = bank;
    out.spiWord = spiWord;
    out.spiRead = spiRead;
    return spiError ? -EIO : 0;
}

// Optional early APSS-only claim. Its cached state reports the result of
// that transaction, not the current IRQ status. Every later use rechecks.
uint32_t nxIpccTrial, nxIpccTrialMode = UINT32_MAX;
bool nxIpccPrimed() {return __atomic_load_n(&nxIpccTrial, __ATOMIC_ACQUIRE) == 2;}
// A single worker owns this snapshot. Preserve the first rejection even
// when an in-progress IPCC dispatch retires before the next observation.
struct NxIrqCheck {
    enum Step : unsigned {
        Ok, Scan, Match, PdcRead, Rescan, Changed, Pin, Version, Bank, Spi, Trigger, Owner, NoAck, Peer
    };
    unsigned step = Ok, id = 0;
    uint32_t flags[3]{};
    bool busy = false;
};
int nxCheckIrqs(unsigned attached, nx_adsp::Pdc6 *result = nullptr, unsigned masked = 0,
                NxIrqCheck *trace = nullptr) {
    if (!attached && nxStagedBoot()) {
        if (!nxIpccPrimed()) return -EBUSY;
        attached = masked = 6;
    } else if (!attached && nxIpccPrimed()) {attached = 2; masked = 2;}
    using S = nx_adsp::IrqSurvey;
    using T = NxIrqCheck;
    S first{}, last{};
    unsigned id = 0;
    auto reject = [&](T::Step step, const S &sample, int rc = -EBUSY) {
        if (trace) {
            trace->step = step;
            trace->id = id;
            for (unsigned i=0; i<3; ++i) trace->flags[i] = sample.flags[i];
            // Classification only. Never admit this sample, acknowledge
            // a pending source, or wait on RSC or a watchdog edge.
            if (attached == 7 && !masked && (step == T::Match || step == T::Changed)) {
                S quiet = sample;
                quiet.flags[1] &= ~(S::Pending | S::Active);
                trace->busy = quiet.flags[1] != sample.flags[1] && quiet.matches(7) &&
                              (step == T::Match || first.same(quiet));
            }
        }
        return rc;
    };
    if (!nxScanIrqs(first, nxAuditAwake, &id)) return reject(T::Scan, first);
    if (!first.matches(attached, masked)) return reject(T::Match, first);
    NxPdcSample route{};
    if (const int rc = nxReadPdc6(route, false, nxAuditAwake)) return reject(T::PdcRead, first, rc);
    if (!nxScanIrqs(last, nxAuditAwake, &id)) return reject(T::Rescan, last);
    if (route.pin.trigger != 6 || route.pin.enabled != 1) return reject(T::Pin, last, -ENOTSUP);
    if (nxStagedBoot()) {
        if (route.version != nx_adsp::Pdc3::version) return reject(T::Version, last);
        if (route.bank != nx_adsp::Pdc3::bit) return reject(T::Bank, last);
        if (!route.spiRead || route.spiWord != (UINT32_MAX ^ nx_adsp::Pdc6::spiMask)) return reject(T::Spi, last);
    }
    if (route.version == nx_adsp::Pdc3::version &&
        (route.level != 0 || route.config != nx_adsp::Pdc3::rising)) return reject(T::Trigger, last, -ENOTSUP);
    if (!first.same(last)) return reject(T::Changed, last);
    if (trace) for (unsigned i=0; i<3; ++i) trace->flags[i] = last.flags[i];
    if (result) *result = route.pin;
    return 0;
}
nx_adsp::Watchdog nxWatchdog{};
// Set only by a successful online claim, before the worker is created.
// The legacy isolated profile can only use an already explicit frame.
uint32_t nxIpccInherited = UINT32_MAX;
bool nxWatchdogOK() {
    if (!nxWatchdog.tripped()) return true;
    if (native_adsp_stats[0] >= 0) fail(StDoorbells, -EIO);
    return false;
}
#endif

// ---- interrupts: acknowledge, record, wake ----
#if defined(NX729J_ADSP) && NX729J_ADSP
bool nxIpccAttached, nxRscAttached, nxWdogAttached;
constexpr uint32_t kEvWdog = 32;
void nxWatchdogIrq(void *) {
    if (nxWatchdog.edge()) wake(kEvWdog);
}
uint32_t nxBlockedSpi;
// Record the first rejected IPCC delivery without logging or waiting
// in IRQ context. A late callback must not overwrite the original cause.
enum NxIpccPhase : uint32_t { IpccLive, IpccCleanup, IpccPowerReturned, IpccRetired };
enum NxIpccFault : uint32_t { IpccBefore = 1, IpccAfter, IpccUnknown };
uint32_t nxIpccPhase, nxIpccAcks;
uint32_t nxIpccAopAcks, nxIpccEmpty;
uint64_t nxIpccFault;
static_assert(__atomic_always_lock_free(sizeof(uint64_t), nullptr), "IPCC IRQ trace");
// The worker publishes the expected shared IRQ pair before the trigger.
// Bits 0..2 are IRQ_ENABLE, 8..10 are the pending bits at completion.
uint32_t nxRscIrqPair;
// A foreign source on a level SPI would immediately retrigger. Quiesce
// our GIC route, without consuming or masking the other client's request.
void nxBlockSpi(uint32_t spi) {
    (void)armcpu_spi_mask(32 + spi, true);
    uint32_t empty = 0;
    (void)__atomic_compare_exchange_n(&nxBlockedSpi, &empty, 32 + spi, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    wake(kEvRsc);
}
void nxBlockIpcc(NxIpccFault reason, uint32_t id = QCOM_IPCC_NONE) {
    const uint64_t phase = __atomic_load_n(&nxIpccPhase, __ATOMIC_ACQUIRE);
    const uint64_t fault = (phase << 40) | (uint64_t(reason) << 32) | id;
    uint64_t empty = 0;
    (void)__atomic_compare_exchange_n(&nxIpccFault, &empty, fault, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    nxBlockSpi(kSpiIpcc);
}
bool nxBlocked() {return __atomic_load_n(&nxBlockedSpi, __ATOMIC_ACQUIRE) != 0;}
// Published before the first unmask and immutable until reboot. Never
// inspect RECV_ID while the APSS frame can consume it on read.
uint32_t nxIpccExpected, nxIpccOwned;
bool nxIpccStable(uint32_t &mode) {
    if (nxBlocked() || !nxAuditAwake()) return false;
    mode = rd(gIpcc, QCOM_IPCC_CONFIG);
    return mode != UINT32_MAX && nxAuditAwake() && !nxBlocked() &&
           rd(gIpcc, QCOM_IPCC_CONFIG) == mode && !nxBlocked() && nxAuditAwake();
}
bool nxIpccExplicit() {
    uint32_t mode;
    return __atomic_load_n(&nxIpccOwned, __ATOMIC_ACQUIRE) &&
           nxIpccStable(mode) && mode == nxIpccExpected &&
           !(mode & QCOM_IPCC_CLEAR_ON_RECV_RD) &&
           __atomic_load_n(&nxIpccOwned, __ATOMIC_ACQUIRE);
}
#endif
void ipccIrq(void *) {
    uint32_t bits = 0;
    for (unsigned n = 0; n < 32; ++n) {
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (!nxIpccExplicit()) {nxBlockIpcc(IpccBefore); break;}
#endif
        const uint32_t id = rd(gIpcc, QCOM_IPCC_RECV_ID);
        if (id == QCOM_IPCC_NONE) {
#if defined(NX729J_ADSP) && NX729J_ADSP
            if (!n) __atomic_fetch_add(&nxIpccEmpty, 1u, __ATOMIC_RELEASE);
#endif
            break;
        }
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (!nxIpccExplicit()) {nxBlockIpcc(IpccAfter, id); break;}
#endif
        if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P)) bits |= kEvSmp2p;
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvGlink;
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvAop;
#if defined(NX729J_ADSP) && NX729J_ADSP
        else {nxBlockIpcc(IpccUnknown, id); break;}
#endif
        wr(gIpcc, QCOM_IPCC_RECV_CLEAR, id);
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP))
            __atomic_fetch_add(&nxIpccAopAcks, 1u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&nxIpccAcks, 1u, __ATOMIC_RELEASE);
#endif
    }
    __atomic_fetch_add(&native_adsp_stats[2], 1, __ATOMIC_RELEASE);
    if (bits) wake(bits);
}
void rscIrq(void *) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    const uint32_t mask = __atomic_load_n(&gRscIrqBits, __ATOMIC_ACQUIRE);
    const uint32_t enabled = rd(gRsc, kRscTcs);
    const uint32_t raw = rd(gRsc, kRscTcs + gLayout.irq_status);
    const uint32_t status = raw & enabled;
    if (raw == UINT32_MAX || (enabled & ~7u) || (status & ~mask)) {
        nxBlockSpi(kSpiRsc);
        return;
    }
    if (!status) return;
    // On this RSC the pending indication may disappear with IRQ_ENABLE.
    // Quiesce the owned level SPI at the GIC instead. Leave the RSC
    // source enabled until both completions and the final W1C are checked.
    const uint32_t pair = __atomic_load_n(&nxRscIrqPair, __ATOMIC_ACQUIRE);
    if ((raw & ~7u) || pair != (enabled | (raw << 8)) ||
        rd(gRsc, kRscTcs + gLayout.irq_status) != raw || rd(gRsc, kRscTcs) != enabled) {
        nxBlockSpi(kSpiRsc);
        return;
    }
    if (__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) ||
        armcpu_spi_mask(32 + kSpiRsc, true) || rd(gRsc, kRscTcs) != enabled ||
        rd(gRsc, kRscTcs + gLayout.irq_status) != raw) {nxBlockSpi(kSpiRsc); return;}
#else
    const uint32_t status = rd(gRsc, kRscTcs + gLayout.irq_status) & gRscIrqBits;
    if (!status) return;
    wr(gRsc, kRscTcs + gLayout.irq_clear, status);
#endif
    __atomic_fetch_add(&native_adsp_stats[15], 1 << 16, __ATOMIC_RELAXED);
    __atomic_fetch_or(&gRscDone, status, __ATOMIC_RELEASE);
    wake(kEvRsc);
}

// Waits for an event up to ms milliseconds; returns the event bits (0: the deadline passed).
uint32_t waitEvents(uint32_t ms) {
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) {clear_wait(current_thread(), THREAD_AWAKENED); return bits;}
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}

void ring(uint32_t client, uint32_t signal) {wr(gIpcc, QCOM_IPCC_SEND, qcom_ipcc_id(client, signal));}
void kickAop(void *) {ring(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickGlink(void *) {ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickSmp2p() {ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);}

// ---- SMEM helpers (allocation under the TCSR hardware mutex) ----
bool lockSmem() {
    // The mutex is held only for the few writes of one allocation by whichever processor has it; it is tried a bounded number of times.
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutex, 0, 1);
        if (rd(gMutex, 0) == 1) return true;
        IODelay(10);
    }
    return false;
}
void unlockSmem() {wr(gMutex, 0, 0);}
int allocItem(uint16_t item, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, &gPart, item, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *item(uint16_t id, uint32_t *size, bool *missing = nullptr) {
    uint32_t at = 0, bytes = 0;
    if (missing) *missing = false;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!gSmem.base || !gPart.offset || !gPart.size || gPart.offset > gSmem.size ||
        gPart.size > gSmem.size - gPart.offset) return nullptr;
#endif
    if (const int rc = qcom_smem_find(&gSmem, &gPart, id, &at, &bytes)) {
        if (missing) *missing = rc == QcomSmemMissing;
        return nullptr;
    }
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (at < gPart.offset || at - gPart.offset >= gPart.size || bytes > gPart.size - (at - gPart.offset)) return nullptr;
    // Both sides of SMP2P use 32-bit words and up to 16 entries.
    if ((id == kItemIn || id == kItemOut) && ((at & 3u) || bytes < QCOM_SMP2P_ITEM_BYTES)) return nullptr;
    // Linux qcom_glink_smem requires exactly 32 descriptor bytes. The AP
    // requests 16 KiB for TX. RX is supplied independently by the DSP.
    if (id == kItemGlinkDesc && ((at & 3u) || bytes != 32)) return nullptr;
    if (id == kItemGlinkTx || id == kItemGlinkRx) {
        // The byte FIFOs wrap at 8-byte message boundaries. Even the
        // smallest command needs 8 bytes plus the 8 + 16 byte reserves.
        const uint32_t minimum = id == kItemGlinkTx ? kGlinkFifo : 8 + 8 + 16;
        if ((bytes & 7u) || bytes < minimum) return nullptr;
    }
#endif
    if (size) *size = bytes;
    return gSmemW.va + at;
}

#if defined(NX729J_ADSP) && NX729J_ADSP
// An allocation can report Exists for an incompatible inherited entry.
// Resolve and validate the actual storage before allowing the first write.
int nxOutputItem(uint16_t id, uint32_t requested, volatile uint8_t *&data, uint32_t *size = nullptr) {
    data = nullptr;
    if (size) *size = 0;
    const int rc = allocItem(id, requested);
    if (rc) return rc;
    data = item(id, size);
    return data ? 0 : QcomSmemCorrupt;
}
#endif

void readCrashReason() {
    QcomSmemPartition global;
    uint32_t at = 0, size = 0;
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&gSmem, &global, kItemCrash, &at, &size) || !size)
        return;
    char text[80];
    size_t n = 0;
    for (; n < sizeof text - 1 && n < size; ++n) {const char c = (char)gSmemW.va[at + n]; if (!c) break; text[n] = c >= 32 && c < 127 ? c : '.';}
    text[n] = 0;
    if (n) note("crash: ", text);
}

// ---- the survey (adsp=1 and the first step of 2): reads only ----
int survey() {
    int32_t bits = 0;
    gPart = {};
    const int partition = qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart);
    volatile uint8_t *in = nullptr;
    if (!partition) {
        bits |= 1 << 8;
        in = item(kItemIn, nullptr);
        if (in) bits |= 1;
        const uint16_t ids[] = {kItemOut, kItemGlinkDesc, kItemGlinkTx, kItemGlinkRx};
        for (unsigned i = 0; i < 4; ++i) if (item(ids[i], nullptr)) bits |= 2 << i;
    }
    QcomSmemPartition global;
    if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global)) bits |= 1 << 9;
    native_adsp_stats[4] = bits;
    native_adsp_stats[3] = -1;
    if (in) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(in);
        view.local_pid = 0; view.remote_pid = kRemotePid;
        const int index = qcom_smp2p_check_in(view.in, 0, kRemotePid) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (index >= 0) native_adsp_stats[3] = (int32_t)qcom_smp2p_in_value(&view, index);
    }
    const uint32_t up = 0xffff;
    native_adsp_stats[5] = (rd(gAoss, 0) == 0x4d41494cu ? 1 : 0) << 12 | (rd(gAoss, 0xc) == up) << 8 | (rd(gAoss, 0x24) == up) << 9 |
                           (rd(gAoss, 0x14) == up) << 10 | (rd(gAoss, 0x2c) == up) << 11;
    native_adsp_stats[6] = (int32_t)rd(gRsc, 0);
#if !defined(NX729J_ADSP) || !NX729J_ADSP
    readCrashReason();
#endif
    return partition;
}

#if defined(NX729J_ADSP) && NX729J_ADSP
constexpr unsigned kNxTcs = 1, kNxIrq = 1u << kNxTcs;
// Written once before launching the online thread. Isolated boots leave
// this empty and continue to validate each vote independently.
nx_wcn::Drv2Handoff nxRscHandoff{};
int nxRscState(uint32_t version) {
    // SM8550 apps RSC DRV2, active TCS1, Linux rpmh-rsc.c v3.0 layout.
    if (((version >> 16) & 0xff) != 3) return -1;
    const auto layout = qcom_rsc_layout(version);
    const uint64_t base = kRscTcs + kNxTcs * layout.tcs_stride;
    const uint32_t status = rd(gRsc, base + layout.status);
    const uint32_t enabled = rd(gRsc, base + layout.cmd_enable);
    const uint32_t pending = rd(gRsc, kRscTcs + layout.irq_status);
    if (status == UINT32_MAX || enabled == UINT32_MAX || pending == UINT32_MAX) return -1;
    return int(status & 1u) | (int(enabled != 0) << 1) | (int((pending & kNxIrq) != 0) << 2);
}
bool nxRscAvailable(uint32_t *initialMask = nullptr) {
    if (nxBlocked() || gLayout.cmd_stride != 24 || nxRscState(rd(gRsc, 0)) != 1) return false;
    // The survey intentionally reads only three registers. A prospective
    // owner must also reject an inherited trigger, active mode or wait set.
    const uint64_t base = kRscTcs + kNxTcs * gLayout.tcs_stride;
    if (rd(gRsc, base + gLayout.control) || rd(gRsc, base + gLayout.wait_for_cmpl)) return false;
    const uint32_t mask = rd(gRsc, kRscTcs);
    const uint32_t pending = rd(gRsc, kRscTcs + gLayout.irq_status);
    if ((mask & ~7u) || (pending & (mask | kNxIrq)) || nxBlocked()) return false;
    if (initialMask) *initialMask = mask;
    return true;
}

// adsp=1 uses only inherited state. Do not map the mutex, IPCC doorbells,
// firmware or any writable region, and never copy a DSP crash string.
void nxSurvey() {
    constexpr IOOptionBits options = kIOMapInhibitCache | kIOMapReadOnly;
    __atomic_store_n(&nx_rsc_sample, -1, __ATOMIC_RELEASE);
    native_adsp_stats[3] = -1;
    if (!mapWindow(gSmemW, kSmem, kSmemSize, options) || !mapWindow(gAoss, kAoss, 0x400, options) ||
        !mapWindow(gRsc, kRscDrv, 0x1000, options)) {
        fail(StMapped, -12);
    } else {
        gSmem = {gSmemW.va, (uint32_t)kSmemSize};
        stage(StMapped);
        const int rc = survey();
        __atomic_store_n(&nx_rsc_sample, nxRscState(uint32_t(native_adsp_stats[6])), __ATOMIC_RELEASE);
        if (rc) fail(StSurveyed, rc);
        else stage(StSurveyed);
    }
    gSmem = {};
    gPart = {};
    unmap(gRsc);
    unmap(gAoss);
    unmap(gSmemW);
    IOLog("NXADSP survey stage=%d err=%d slave=%d items=%x aoss=%x rsc=%x\n",
          native_adsp_stats[0], native_adsp_stats[1], native_adsp_stats[3], unsigned(native_adsp_stats[4]),
          unsigned(native_adsp_stats[5]), unsigned(native_adsp_stats[6]));
}
#endif

void service(uint32_t bits);

// ---- RPMh proxy votes ----
bool readCmdDb(uint8_t *copy, IOOptionBits options = kIOMapInhibitCache) {
    Window db = {};
    if (!mapWindow(db, kCmdDb, kCmdDbSize, options)) return false;
    for (uint64_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = rd(db, i); memcpy(copy + i, &w, 4);}
    unmap(db);
    return true;
}
QcomRpmhResource gLcx, gLmx;
bool gIrq;
#if defined(NX729J_ADSP) && NX729J_ADSP
// Only the ADSP thread owns this flag. A failed transaction, including
// failed cleanup, must never be reused by rollback or a second vote.
bool nxVoteInFlight;
constexpr uint32_t nxActive = 1u << 16, nxTriggered = nxActive | (1u << 24);
// Read only the three AP active slots. The boot-time wireless seal is
// not proof that the other slots stayed unchanged through this IRQ.
// Only used with the full active RSC mapping, never the 4 KiB survey.
struct NxRscPeers {
    enum Phase { Idle, Prepared, Completed, Retired };
    nx_wcn::Drv2Snapshot first{};
    bool check(uint32_t enabled, Phase phase) {
        nx_wcn::Drv2Snapshot d{};
        nx_wcn::observeDrv2([](uint32_t off,uint32_t &v) {
            if ((off&3u) || off>=0x2000 || nxBlocked()) return false;
            v=rd(gRsc,off);
            return true;
        },d);
        const bool completed = phase == Completed || phase == Retired;
        if (!d.version || d.irqEnable!=enabled || (d.irqStatus&~7u) ||
            bool(d.irqStatus&kNxIrq)!=completed || nxBlocked()) return false;
        // Bind our own slot to the same double-read snapshot as its peers.
        // The wait words retained by WLAN/Goodix are not TCS1 ownership.
        // Both votes must be intact before the trigger and after completion,
        // then disabled before acknowledging our pending IRQ.
        const auto &own = d.tcs[kNxTcs];
        const uint32_t control = phase == Prepared ? nxActive : phase == Completed ? nxTriggered : 0;
        const uint32_t commands = control ? 3u : 0u;
        if (own.status != 1 || own.control != control ||
            own.wait != commands || own.enabled != commands) return false;
        for (unsigned i=0;i<=2;i+=2) {
            const auto &t=d.tcs[i];
            if (t.status!=1 || t.control || t.enabled ||
                (t.wait && t.wait!=(i?7u:1u))) return false;
        }
        if (!first.version) {
            if (phase != Idle || (enabled&d.irqStatus)) return false;
            // An otherwise valid pair of reads can be stable at a new
            // value after firmware I/O or between acquire and release.
            if (nxRscHandoff.version && !nxRscHandoff.matchesIdle(d)) return false;
            first=d;
        }
        return first.version==d.version && first.config==d.config &&
               first.tcs[0].wait==d.tcs[0].wait && first.tcs[2].wait==d.tcs[2].wait &&
               (first.irqEnable&~kNxIrq)==(d.irqEnable&~kNxIrq) &&
               first.irqStatus==(d.irqStatus&~kNxIrq);
    }
};
// v3 CMD_STATUS: TRIGGERED[0], ISSUED[8], COMPLETED[16]. A retained
// 0x10101 is legal at rest, but never substitutes for this vote's IRQ.
constexpr uint32_t nxCmdTriggered = 1u, nxIssued = 1u << 8, nxComplete = 1u << 16;
constexpr uint32_t nxCmdBits = nxCmdTriggered | nxIssued | nxComplete;
struct NxVoteTrace {
    enum Step : unsigned { Inherited = 1, Program, Prepared, Arm, Trigger, Wait,
                           Completion, Retire, Ack, Restore, Rearm };
    uint32_t enabled = UINT32_MAX, pending = UINT32_MAX, status = UINT32_MAX;
    uint32_t cmd[2] = {UINT32_MAX, UINT32_MAX}, offset = UINT32_MAX, value = UINT32_MAX;
    int error(Step step, int rc = -5) const {
        // No extra MMIO on a failure path. These are the last observations
        // made by the worker, not a live snapshot of the controller.
        if (!__atomic_load_n(&nx_rsc_failure[0], __ATOMIC_ACQUIRE)) {
            const uint32_t fields[] = {uint32_t(__atomic_load_n(&native_adsp_stats[15], __ATOMIC_ACQUIRE)),
                                       enabled, pending, status, cmd[0], cmd[1], offset, value};
            for (unsigned i = 0; i < 8; ++i)
                __atomic_store_n(&nx_rsc_failure[i + 1], fields[i], __ATOMIC_RELAXED);
            __atomic_store_n(&nx_rsc_failure[0], unsigned(step), __ATOMIC_RELEASE);
        }
        return rc;
    }
};
bool nxVotePending(uint32_t armed, NxVoteTrace &trace) {
    trace.pending = rd(gRsc, kRscTcs + gLayout.irq_status);
    trace.enabled = rd(gRsc, kRscTcs);
    return !(trace.pending & ~7u) && (trace.pending & armed) == kNxIrq &&
           trace.enabled == armed && !nxBlocked();
}
// Wait for the interrupt and both command completions. A late CMD_STATUS
// can be retried. A malformed read or changed ownership cannot.
int nxVoteDone(uint32_t armed, NxVoteTrace &trace) {
    if (nxBlocked()) return -5;
    if (!(__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & kNxIrq)) return 0;
    const uint64_t base = kRscTcs + kNxTcs * gLayout.tcs_stride;
    trace.status = rd(gRsc, base + gLayout.status);
    if (trace.status > 1 || !nxVotePending(armed, trace)) return -5;
    for (unsigned i = 0; i < 2; ++i)
        trace.cmd[i] = rd(gRsc, base + gLayout.cmd_data + 4u + i * gLayout.cmd_stride);
    bool done = trace.status == 1;
    for (const auto cmd : trace.cmd) {
        if (cmd & ~nxCmdBits) return -5;
        if (!(cmd & nxComplete)) done = false;
        else if ((cmd & nxCmdTriggered) && !(cmd & nxIssued)) return -5;
    }
    return done ? 1 : 0;
}
int vote(uint32_t lcx, uint32_t lmx) {
    uint32_t irqEnable;
    if (!gIrq || nxVoteInFlight || !nxRscAvailable(&irqEnable)) return -16;
    const uint32_t addresses[] = {gLcx.address, gLmx.address}, values[] = {lcx, lmx};
    if (addresses[0] == addresses[1] || (lcx == 0) != (lmx == 0) ||
        lcx >= gLcx.level_count || lmx >= gLmx.level_count) return -22;
    for (unsigned i = 0; i < 2; ++i)
        if ((addresses[i] >> 16) != 3 || (addresses[i] & 3u) || values[i] >= QCOM_RPMH_MAX_LEVELS) return -22;
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gLayout, kNxTcs, addresses, values, 2, writes, 16);
    if (!n) return -22;
    const uint64_t base = kRscTcs + kNxTcs * gLayout.tcs_stride;
    const uint32_t armed = irqEnable | kNxIrq;
    NxRscPeers peers{};
    if (!peers.check(irqEnable, NxRscPeers::Idle)) return -16;
    using T = NxVoteTrace;
    T trace{};
    trace.enabled = irqEnable;
    trace.pending = peers.first.irqStatus;
    auto put = [&](uint64_t off, uint32_t value, uint32_t prior = 0) {
        if (nxBlocked()) return false;
        trace.offset = uint32_t(off);
        wr(gRsc, off, value);
        // rpmh-rsc.c write_tcs_reg_sync: CONTROL can be posted. Only
        // wait on the known old value. Never rewrite a trigger on timeout.
        trace.value = rd(gRsc, off);
        if (off == base + gLayout.control) {
            for (unsigned i = 0; i < 32 && trace.value == prior && prior != value; ++i) {
                if (nxBlocked() || !nxAuditAwake()) return false;
                IODelay(1);
                trace.value = rd(gRsc, off);
            }
        }
        return trace.value == value && !nxBlocked();
    };
    auto matches = [&](uint32_t control) {
        if (rd(gRsc, base + gLayout.control) != control ||
            rd(gRsc, base + gLayout.wait_for_cmpl) != 3 || rd(gRsc, base + gLayout.cmd_enable) != 3) return false;
        for (unsigned i = 0; i < 2; ++i) {
            const uint64_t cmd = base + i * gLayout.cmd_stride;
            if (rd(gRsc, cmd + gLayout.cmd_msgid) != 0x10108 ||
                rd(gRsc, cmd + gLayout.cmd_addr) != addresses[i] ||
                rd(gRsc, cmd + gLayout.cmd_data) != values[i]) return false;
        }
        return true;
    };
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t cmd = trace.cmd[i] = rd(gRsc, base + gLayout.cmd_data + 4u + i * gLayout.cmd_stride);
        if (cmd && cmd != nxComplete && cmd != (nxIssued | nxComplete) && cmd != nxCmdBits)
            return trace.error(T::Inherited);
    }
    trace.cmd[0] = trace.cmd[1] = UINT32_MAX;
    nxVoteInFlight = true;
    native_adsp_stats[15] = (native_adsp_stats[15] & ~0xffff) | int32_t(lcx | lmx << 8 | (1u << 15));
    __atomic_store_n(&gRscDone, 0, __ATOMIC_RELEASE);
    // No pre-emptive IRQ acknowledgement. Verify both commands before
    // publishing the interrupt owner and issuing the final trigger.
    for (unsigned i = 0; i + 1 < n; ++i)
        if (writes[i].offset != gLayout.irq_clear && !put(kRscTcs + writes[i].offset, writes[i].value))
            return trace.error(T::Program);
    trace.status = rd(gRsc, base + gLayout.status);
    if (trace.status != 1 || !matches(nxActive) || !peers.check(irqEnable, NxRscPeers::Prepared) ||
        (trace.enabled = rd(gRsc, kRscTcs)) != irqEnable ||
        (trace.pending = rd(gRsc, kRscTcs + gLayout.irq_status)) != peers.first.irqStatus)
        return trace.error(T::Prepared);
    if ((armed != irqEnable && !put(kRscTcs, armed)) || !peers.check(armed, NxRscPeers::Prepared) ||
        (trace.enabled = rd(gRsc, kRscTcs)) != armed ||
        (trace.pending = rd(gRsc, kRscTcs + gLayout.irq_status)) != peers.first.irqStatus)
        return trace.error(T::Arm);
    __atomic_store_n(&nxRscIrqPair, armed | ((peers.first.irqStatus|kNxIrq)<<8), __ATOMIC_RELEASE);
    __atomic_store_n(&gRscIrqBits, kNxIrq, __ATOMIC_RELEASE);
    if (!put(base + gLayout.control, nxTriggered, nxActive)) return trace.error(T::Trigger);
    trace.status = UINT32_MAX;
    uint64_t deadline;
    clock_interval_to_deadline(100, kMillisecondScale, &deadline);
    uint32_t deferred = 0;
    // A handover callback can itself vote. Keep other messages pending until
    // the caller has finished with TCS1 instead of recursing into service().
    int done = nxVoteDone(armed, trace);
    while (!done && mach_absolute_time() < deadline) {
        deferred |= waitEvents(10) & ~kEvRsc;
        done = nxVoteDone(armed, trace);
    }
    if (deferred) __atomic_fetch_or(&gPending, deferred, __ATOMIC_RELEASE);
    if (done <= 0) return trace.error(T::Wait, done ? done : -60);
    // Linux rpmh-rsc.c __tcs_set_trigger(false): clear trigger before
    // clearing active mode. Retire the two slots before acknowledging IRQ.
    if (!matches(nxTriggered) || !peers.check(armed, NxRscPeers::Completed)) return trace.error(T::Completion);
    if (!put(base + gLayout.control, nxActive, nxTriggered) || !put(base + gLayout.control, 0, nxActive) ||
        !put(base + gLayout.cmd_enable, 0) || !put(base + gLayout.wait_for_cmpl, 0) ||
        !peers.check(armed, NxRscPeers::Retired) || !nxVotePending(armed, trace) ||
        trace.pending != (peers.first.irqStatus | kNxIrq)) return trace.error(T::Retire);
    wr(gRsc, kRscTcs + gLayout.irq_clear, kNxIrq);
    trace.pending = rd(gRsc, kRscTcs + gLayout.irq_status);
    if (trace.pending != peers.first.irqStatus || !nxRscAvailable(&trace.enabled) ||
        trace.enabled != armed || !peers.check(armed, NxRscPeers::Idle)) return trace.error(T::Ack);
    if ((irqEnable != armed && (rd(gRsc, kRscTcs) != armed || !put(kRscTcs, irqEnable))) ||
        !peers.check(irqEnable, NxRscPeers::Idle)) return trace.error(T::Restore);
    trace.enabled = irqEnable;
    __atomic_store_n(&gRscIrqBits, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&nxRscIrqPair, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gRscDone, 0, __ATOMIC_RELEASE);
    const uint32_t count = uint32_t(__atomic_load_n(&native_adsp_stats[15], __ATOMIC_ACQUIRE)) >> 16;
    if (nxBlocked() || !count || armcpu_nx_rsc_rearm(rscIrq, count) || nxBlocked()) return trace.error(T::Rearm);
    nxVoteInFlight = false;
    native_adsp_stats[15] = native_adsp_stats[15] & ~(1 << 15);
    return 0;
}
#else
int gTcs = -1;

// Votes both rails to the given ARC index pair through active TCS 1 and waits up to 100 ms for its done interrupt. The active TCSs are 0
// to 2 (tcs-config lists the active type first); the WiFi bring-up sends through TCS 0, so the two never share one. A request whose done
// interrupt is not seen still counts (bit 15 of [15]): the WiFi rails show such requests take effect.
int vote(uint32_t lcx, uint32_t lmx) {
    if (gTcs < 0) {
        gTcs = 1;
        gRscIrqBits = 1u << gTcs;
        wr(gRsc, kRscTcs + 0, rd(gRsc, kRscTcs + 0) | gRscIrqBits);  // IRQ_ENABLE for our TCS
    }
    const uint32_t addresses[2] = {gLcx.address, gLmx.address}, values[2] = {lcx, lmx};
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gLayout, (unsigned)gTcs, addresses, values, 2, writes, 16);
    if (!n) return -22;
    __atomic_store_n(&gRscDone, 0, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < n; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    uint64_t deadline;
    clock_interval_to_deadline(100, kMillisecondScale, &deadline);
    while (!(__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits) && mach_absolute_time() < deadline) service(waitEvents(20));
    bool done = (__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits) != 0;
    if (!done && (rd(gRsc, kRscTcs + gLayout.irq_status) & gRscIrqBits)) done = true;  // one look in case the line is not ours
    const unsigned m = qcom_rpmh_finish(&gLayout, (unsigned)gTcs, writes, 16);
    for (unsigned i = 0; i < m; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    native_adsp_stats[15] = (native_adsp_stats[15] & ~0xffff) | (int32_t)(lcx | lmx << 8 | (done ? 0 : 1u << 15));
    return 0;
}

#endif

// ---- secure world calls ----
// Yielding PAS calls, all on the ADSP thread: each attempt holds the board's SCM lock through its resumes (ShengScm.h), not
// across the busy pause.
struct ScmResult {int64_t x0; uint64_t x1;};
ScmResult scm(uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c) {
    ScmResult result = {-1, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(QCOM_SCM_SVC_PIL, command), session = 0;
        unsigned resumes = 0;
        sheng_scm_lock();
        for (;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = arginfo, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = 0, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {(int64_t)x0, x1};
            if ((int64_t)x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000) break;
            function = QCOM_SCM_INTERRUPTED;  // resume the interrupted call in its session
            session = x6;
        }
        sheng_scm_unlock();
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    native_adsp_stats[13] = (int32_t)result.x0;
    native_adsp_stats[14] = (int32_t)result.x1;
    return result;
}
bool scmOk(const ScmResult &r) {return r.x0 == 0 && r.x1 == 0;}

void cleanToPoc(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// ---- a firmware image: parsed from its file, metadata handed over, segments written into the carveout ----
struct Image {  // plain data, zero at start: the two live in static storage (a few KiB of header table each, kept off the stack)
    void *file;
    uint64_t size;
    QcomMdtImage mdt;
    IOBufferMemoryDescriptor *meta;
};
Image gDtbImage, gAdspImage;
int fileRead(void *context, uint64_t offset, void *to, size_t length) {return sheng_fw_read(context, offset, to, length);}
void release(Image &image) {
    if (image.file) sheng_fw_close(image.file);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (image.meta) image.meta->complete();
#endif
    if (image.meta) image.meta->release();
    image.file = nullptr; image.meta = nullptr;
}
int openImage(Image &image, const char *path) {
    int rc = sheng_fw_open(path, &image.file, &image.size);
    if (rc) {image.file = nullptr; return rc;}
    rc = qcom_mdt_parse(&image.mdt, image.size, fileRead, image.file);
    if (rc) release(image);
    return rc ? 1000 - rc : 0;
}
// init_image with the metadata in physically contiguous memory, then the memory setup of a relocatable image.
int authenticateHeader(Image &image, uint32_t pas, uint64_t base) {
    const uint64_t bytes = qcom_mdt_metadata_size(&image.mdt);
    image.meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes,
                                                                 0xfffffffffffff000ull);
    if (!image.meta) return -12;
    if (image.meta->prepare() != kIOReturnSuccess) {
        image.meta->release();
        image.meta = nullptr;
        return -12;
    }
    uint8_t *va = static_cast<uint8_t *>(image.meta->getBytesNoCopy());
#if defined(NX729J_ADSP) && NX729J_ADSP
    IOByteCount length = 0;
    const uint64_t phys = image.meta->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    if (!va || !phys || (phys & 4095) || length < bytes) return -12;
#endif
    if (qcom_mdt_metadata(&image.mdt, fileRead, image.file, va, bytes)) return -5;
    cleanToPoc(va, bytes);
#if !defined(NX729J_ADSP) || !NX729J_ADSP
    const uint64_t phys = image.meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
#endif
    if (!scmOk(scm(QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), pas, phys, 0))) return -1;
    if (image.mdt.relocatable &&
        !scmOk(scm(QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), pas, base, qcom_mdt_span(&image.mdt))))
        return -2;
    return 0;
}
int loadSegments(Image &image, uint64_t base, uint64_t size) {
    Window region = {};
    if (!mapWindow(region, base, size, kIOMapWriteCombineCache)) return -12;
    constexpr size_t kChunk = 256 * 1024;
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
    int rc = bounce ? 0 : -12;
    for (unsigned i = 0; !rc && i < image.mdt.count; ++i) {
        const QcomMdtSegment &s = image.mdt.segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(&image.mdt, i, base, size, &at)) {rc = -7; break;}
        uint8_t *to = const_cast<uint8_t *>(region.va) + at;
        for (uint64_t done = 0; !rc && done < s.file_size;) {
            const size_t n = s.file_size - done < kChunk ? (size_t)(s.file_size - done) : kChunk;
            if (sheng_fw_read(image.file, s.file_offset + done, bounce, n)) {rc = -5; break;}
            memcpy(to + done, bounce, n);
            done += n;
        }
        if (!rc && s.memory_size > s.file_size) bzero(to + s.file_size, (size_t)(s.memory_size - s.file_size));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (bounce) IOFreeData(bounce, kChunk);
    unmap(region);
    return rc;
}

// ---- events ----
uint32_t gSlave;
bool gHandedOver;
#if defined(NX729J_ADSP) && NX729J_ADSP
bool nxSmp2pPaused, nxClientPending;
#endif
void serviceSmp2p() {
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdogOK()) return;
    // Preserve evidence of a live peer until nxCanLoad rejects the launch.
    // An intervening zero must not make the inherited DSP look idle again.
    const bool started = native_adsp_stats[0] >= StStarted;
    if (!started && gSlave) return;
#endif
    if (!gP2p.in) {
        if (volatile uint8_t *in = item(kItemIn, nullptr)) gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        else return;
    }
    uint32_t value = 0, changed = 0;
#if defined(NX729J_ADSP) && NX729J_ADSP
    const int ring = qcom_smp2p_service_tracked(&gP2p, "slave-kernel", started, &value, &changed);
    if (ring < 0 && !nxSmp2pPaused) nxBatteryInterrupted();
    nxSmp2pPaused = ring < 0;
    if (nxSmp2pPaused) {
        // An unreadable entry is neither an idle DSP nor a fatal signal.
        native_adsp_stats[3] = -1;
        return;
    }
    if (!nxWatchdogOK()) return;
    if (ring > 0) kickSmp2p();
#else
    if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
#endif
    gSlave = value;
    native_adsp_stats[3] = (int32_t)value;
    if ((changed & value & kFatal)) readCrashReason();
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (value & kFatal) {
        if (native_adsp_stats[0] >= StStarted) fail(StReady, -5);
        return;
    }
#endif
    if ((value & kHandover) && !gHandedOver) {
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (native_adsp_stats[0] < StStarted || !nxWatchdog.allowHandover()) return;
        if (const int rc = vote(0, 0)) {fail(StRails, rc); return;}
        gHandedOver = true;
#else
        gHandedOver = true;
        vote(0, 0);  // the DSP holds its own votes now
#endif
    }
}

#if defined(NX729J_ADSP) && NX729J_ADSP
// A GLINK interrupt can arrive in the same batch as a malformed SMP2P
// update. Hold that work, including timer-driven sends, until a real
// inbound doorbell confirms the original slot. Never retry in a busy loop.
bool nxClientEvents(uint32_t bits) {
    if (!nxWatchdogOK()) return false;
    if (bits & (kEvSmp2p | kEvGlink)) serviceSmp2p();
    if (native_adsp_stats[0] < 0 || !nxWatchdogOK()) return false;
    if (bits & (kEvGlink | kEvSend)) nxClientPending = true;
    if (nxSmp2pPaused || !nxClientPending || !nxWatchdog.allowClients()) return false;
    nxClientPending = false;
    return true;
}
#endif

void applyClients();
void pumpSends();
void serviceGlink() {
    if (!gGlinkStarted) return;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdogOK() || !nxWatchdog.allowClients()) return;
#endif
    if (!gGlink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = item(kItemGlinkRx, &size)) qcom_glink_set_rx(&gGlink, rx, size);
    }
#if defined(NX729J_ADSP) && NX729J_ADSP
    const auto before = gNxBattery.report.phase;
    const bool hadCapacity = gNxBattery.report.capacity >= 0;
    gNxBattery.poll(gGlink, false);
    if (!nxWatchdogOK()) return;
#endif
    qcom_glink_poll(&gGlink);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdogOK()) return;
    gNxBattery.poll(gGlink, true);
    if (!nxWatchdogOK()) return;
    const auto &view = gNxBattery.report;
    // A USB notification during a GET can invalidate the previous
    // reading without a phase transition. Withdraw it from all readers.
    const bool changed = before != view.phase || hadCapacity != (view.capacity >= 0);
    if (changed)
        nxStoreBattery(nx_battery::Reading::capture(view));
    nxPortService();
    if (!nxWatchdogOK()) return;
    if (changed) {
        IOLog("NXBAT phase=%u percent=%d usb_online=%d\n", unsigned(view.phase), view.capacity, view.usbOnline);
    }
#endif
    pumpSends();
    uint32_t up = 0;
    for (unsigned i = 0, n = registeredClients(); i < n; ++i)
        if (gClients[i].glink && gClients[i].glink->up) up |= 1u << i;
    native_adsp_stats[9] = (int32_t)gGlink.rx_messages;
    native_adsp_stats[10] = (int32_t)gGlink.tx_messages;
    native_adsp_stats[11] = (int32_t)(up | (uint32_t)gGlink.version_agreed << 14 | (uint32_t)gGlink.broken << 15);
    native_adsp_stats[12] = (int32_t)gGlink.unknown_opens;
    if (gGlink.unknown_opens && strncmp(native_adsp_text, "crash: ", 7)) note("open: ", gGlink.unknown_names);
    if (gGlink.version_agreed && native_adsp_stats[0] >= StReady && native_adsp_stats[0] < StGlink) stage(StGlink);
    if (up && native_adsp_stats[0] >= StGlink) stage(StChannel);
}
void service(uint32_t bits) {
    if (bits & kEvAop) qcom_qmp_step(&gQmp);
#if defined(NX729J_ADSP) && NX729J_ADSP
    // During rollback only the AOP mailbox may still need servicing.
    if (native_adsp_stats[0] < 0) return;
    if (nxBlocked()) {fail(StDoorbells, -16); return;}
    if (!nxClientEvents(bits)) return;
    if (nxStagedBoot() && (!(gSlave & kReady) || !nxAuditAwake() || !nx_touch_supply_ready())) return;
#else
    if (bits & (kEvSmp2p | kEvGlink)) serviceSmp2p();
    if (!(bits & (kEvGlink | kEvSend))) return;
#endif
    applyClients();
    serviceGlink();
}
// Runs events until done() holds or ms pass; returns done().
#if defined(NX729J_ADSP) && NX729J_ADSP
// A notification may be serviced before READY is visible in the
// already negotiated slave-kernel slot. Only follow up that notification.
// Do not negotiate a new peer or resume a suspended session on a timer.
bool nxAwaitingSignal() {
    return native_adsp_stats[0] == StStarted && !nxSmp2pPaused && !nxBlocked() &&
           nxWatchdog.state() == nx_adsp::Watchdog::AwaitReady && nxAuditAwake() &&
           gP2p.in && gP2p.negotiated && gP2p.seen_entries && !(gSlave & (kReady | kFatal));
}
void nxRecheckReady() {
    uint32_t prior = 0;
    for (unsigned pass=0; pass<2; ++pass) {
        if (!nxAwaitingSignal() ||
            reinterpret_cast<volatile uint32_t *>(item(kItemIn, nullptr)) != gP2p.in ||
            qcom_smp2p_check_in(gP2p.in, 0, kRemotePid)) return;
        const int index = qcom_smp2p_find_in(&gP2p, "slave-kernel");
        if (index < 0 || gP2p.seen_entries != (1u << index)) return;
        const uint32_t value = qcom_smp2p_in_value(&gP2p, index);
        if (!(value & (kReady | kFatal)) || (pass && value != prior)) return;
        prior = value;
    }
    if (nxAwaitingSignal()) serviceSmp2p();
}
#endif
template <typename F> bool waitUntil(uint32_t ms, F done) {
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
#if defined(NX729J_ADSP) && NX729J_ADSP
    bool followUp = false, used = false;
#endif
    while (!done()) {
        const uint64_t now = mach_absolute_time();
        if (now >= deadline) return done();
        uint64_t left = 0;
        absolutetime_to_nanoseconds(deadline - now, &left);
        uint32_t interval = (uint32_t)(left / 1000000) + 1;
#if defined(NX729J_ADSP) && NX729J_ADSP
        // One short wait within the existing 5 s window. A second
        // real notification takes precedence over a delayed read.
        if (followUp && interval > 5) interval = 5;
        const uint32_t bits = waitEvents(interval);
        service(bits);
        if (followUp) {
            followUp = false;
            if (!(bits & (kEvSmp2p | kEvGlink)) && !done() && mach_absolute_time() < deadline)
                nxRecheckReady();
        } else if (!used && (bits & kEvSmp2p) && nxAwaitingSignal()) {
            used = followUp = true;
        }
#else
        service(waitEvents(interval));
#endif
    }
    return true;
}

// ---- client glue (DSP thread side) ----
void clientState(void *context, QcomGlinkChannel *, int up) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdog.allowClients()) return;
#endif
    ShengAdspChannel *c = static_cast<ShengAdspChannel *>(context);
#if defined(NX729J_ADSP) && NX729J_ADSP
    // The router drops the old peer on CLOSE/OPEN. Do not deliver a
    // delayed HELLO, service reply or charger ACK into a later session.
    // Only this thread consumes the queue. Call back without its lock.
    if (!up && !strcmp(c->name, "IPCRTR")) {
        IOLockLock(gClientLock);
        c->head = c->count = 0;
        IOLockUnlock(gClientLock);
    }
#endif
    if (c->client.state) c->client.state(c->context, up);
}
void clientReceive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdog.allowClients()) return;
#endif
    ShengAdspChannel *c = static_cast<ShengAdspChannel *>(context);
    if (c->client.receive) c->client.receive(c->context, data, length);
}
void applyClients() {
    if (!gGlinkStarted) return;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdog.allowClients()) return;
#endif
    const QcomGlinkClient glue = {clientState, clientReceive};
    IOLockLock(gClientLock);
    for (unsigned i = 0; i < gClientCount; ++i) {
        ShengAdspChannel &c = gClients[i];
        if (!c.glink) c.glink = qcom_glink_channel(&gGlink, c.name, c.intent_size, c.intent_count, c.storage, &glue, &c, c.initiator);
    }
    IOLockUnlock(gClientLock);
}
// The audio channel's send state, for the log: [0] sent, [1] deferred (no intent or FIFO room), [2] refused otherwise, [3] queued now,
// [4] intent asked (0/1), [5] valid remote intents, [6] the largest remote intent, [7] the last deferred length
void noteChannel(const ShengAdspChannel &c, int rc, uint32_t length) {
    if (strcmp(c.name, "adsp_apps")) return;
    if (rc == QcomGlinkOk) native_adsp_audio[0] = native_adsp_audio[0] + 1;
    else if (rc == QcomGlinkAgain) {native_adsp_audio[1] = native_adsp_audio[1] + 1; native_adsp_audio[7] = (int32_t)length;}
    else native_adsp_audio[2] = native_adsp_audio[2] + 1;
    native_adsp_audio[3] = (int32_t)c.count;
    native_adsp_audio[4] = c.glink->intent_asked;
    int32_t valid = 0, largest = 0;
    for (unsigned k = 0; k < QCOM_GLINK_MAX_REMOTE_INTENTS; ++k)
        if (c.glink->remote[k].valid) {++valid; if ((int32_t)c.glink->remote[k].size > largest) largest = (int32_t)c.glink->remote[k].size;}
    native_adsp_audio[5] = valid;
    native_adsp_audio[6] = largest;
}
void pumpSends() {
    for (unsigned i = 0, n = registeredClients(); i < n; ++i) {
        ShengAdspChannel &c = gClients[i];
        if (!c.glink || !c.glink->up) continue;
        for (;;) {
            IOLockLock(gClientLock);
            if (!c.count) {IOLockUnlock(gClientLock); break;}
            Message *m = &c.queue[c.head];
            IOLockUnlock(gClientLock);
            // Only this thread takes messages off the queue, so m stays valid while the lock is dropped for the send.
#if defined(NX729J_ADSP) && NX729J_ADSP
            if (!nxWatchdogOK() || !nxWatchdog.allowClients()) return;
#endif
            const int rc = qcom_glink_send(&gGlink, c.glink, m->data, m->length);
            noteChannel(c, rc, m->length);
            if (rc != QcomGlinkOk) break;
            IOLockLock(gClientLock);
            c.head = (c.head + 1) % kQueue;
            c.count--;
            IOLockUnlock(gClientLock);
        }
    }
}

#if defined(NX729J_ADSP) && NX729J_ADSP
#include "NxSensorSend.inc"
#endif

// ---- the bring-up ----
#if defined(NX729J_ADSP) && NX729J_ADSP
bool nxIpccCandidate(uint32_t &mode) {
    if (!nxIpccStable(mode)) return false;
    if (nxIpccPrimed() && (mode != nxIpccTrialMode || (mode & QCOM_IPCC_CLEAR_ON_RECV_RD))) return false;
    if (!nxRscHandoff.version) return !(mode & QCOM_IPCC_CLEAR_ON_RECV_RD);
    return mode == nxIpccInherited;
}
bool nxDoorbellsAvailable() {
    if (!armcpu_spi_mask) {fail(StDoorbells, -19); return false;}
    uint32_t mode;
    if (!(__atomic_load_n(&nxIpccOwned, __ATOMIC_ACQUIRE) ? nxIpccExplicit() : nxIpccCandidate(mode))) {
        fail(StDoorbells, -ENOTSUP);
        return false;
    }
    // Online preflight precedes the first SMEM write. Keep the same
    // constraint while reserving and enabling the three interrupt lines.
    NxRscPeers peers{};
    if (!nxRscAvailable() || (nxRscHandoff.version && !peers.check(nxRscHandoff.irqEnable, NxRscPeers::Idle))) {
        fail(StRails, -16);
        return false;
    }
    return true;
}
// Like Linux qcom-ipcc.c probe, take ownership for the life of this boot.
// ArmCpu reserves 261 exclusively and keeps all three parents masked.
// No RX enable, pending clear, DSP release or power request in this step.
int nxIpccAdoptMasked() {
    if (!nxIpccAttached || !nxWdogAttached || !nxRscAttached ||
        __atomic_load_n(&nxIpccOwned, __ATOMIC_ACQUIRE)) return -EBUSY;
    uint32_t before, mode;
    if (!nxIpccCandidate(before)) return -EBUSY;
    const uint32_t desired = before & ~QCOM_IPCC_CLEAR_ON_RECV_RD;
    if (before != desired) {
        if (!nxRscHandoff.version || !nxDoorbellsAvailable() || !nxWatchdogOK()) return -EBUSY;
        if (const int rc = nxCheckIrqs(7, nullptr, 7)) return rc;
        if (!nxIpccCandidate(mode) || mode != before) return -EBUSY;
        wr(gIpcc, QCOM_IPCC_CONFIG, desired);
    }
    if (!nxIpccStable(mode) || mode != desired) return -EIO;
    // Do not drain even a familiar stale message from a prior owner.
    if (nxRscHandoff.version) {
        if (const int rc = nxCheckIrqs(7, nullptr, 7)) return rc;
        if (!nxIpccStable(mode) || mode != desired || rd(gIpcc, QCOM_IPCC_RECV_ID) != QCOM_IPCC_NONE ||
            !nxIpccStable(mode) || mode != desired) return -EBUSY;
    }
    nxIpccExpected = desired;
    __atomic_store_n(&nxIpccOwned, 1u, __ATOMIC_RELEASE);
    return 0;
}
#endif
bool attachIrqs() {
#if defined(NX729J_ADSP) && NX729J_ADSP
    using Pin = nx_adsp::Pdc6;
    // Do not inherit generic SMP round-robin placement. Reserve all three
    // disabled before enabling the watchdog, then the two level sources.
    struct Line { uint32_t id, bit; void (*handler)(void *); bool *attached; };
    const Line lines[] = {{32 + kSpiIpcc,2,ipccIrq,&nxIpccAttached},
                          {32 + kSpiRsc,1,rscIrq,&nxRscAttached},
                          {Pin::intid,4,nxWatchdogIrq,&nxWdogAttached}};
    unsigned held = nxIpccPrimed() ? 2u : 0u;
    if (held && (!nxIpccAttached || !nxRscHandoff.version)) {fail(StDoorbells,-EBUSY); return false;}
    if (nxStagedBoot()) {
        if (!held || !nxWdogAttached || nxRscAttached || !nxWatchdogOK()) {
            fail(StDoorbells,-EBUSY);
            return false;
        }
        held |= 4u; // Reuse the exact masked watchdog reservation. Only RSC is new.
    }
    for (const auto &line : lines) {
        if (line.bit & held) continue;
        if (!nxDoorbellsAvailable()) return false;
        if (const int rc = nxCheckIrqs(held, nullptr, held)) {fail(StDoorbells,rc); return false;}
        if (const int rc = armcpu_nx_adsp_reserve(line.id,line.handler)) {
            if (line.id == 32 + kSpiRsc) native_adsp_stats[15] |= 0x80 << 16;
            fail(StDoorbells,rc);
            return false;
        }
        *line.attached = true;
        held |= line.bit;
    }
    if (const int rc = nxCheckIrqs(7, nullptr, held)) {fail(StDoorbells,rc); return false;}
    if (const int rc = nxIpccAdoptMasked()) {fail(StDoorbells,rc); return false;}
    const unsigned order[] = {2,0,1};
    for (unsigned i : order) {
        if (!nxWatchdogOK() || !nxDoorbellsAvailable()) return false;
        const Line &line = lines[i];
        uint32_t observed = 0;
        int check = armcpu_nx_adsp_enable(line.id,line.handler,&observed);
        held &= ~line.bit;
        Pin pin{};
        if (!check) check = nxCheckIrqs(7, &pin, held);
        if (i == 2 ? !nxWatchdog.confirm(pin, check, line.id, observed)
                   : (check || (observed & ~0xff00u) != 3u)) {
            fail(StDoorbells, check ? check : -EIO);
            return false;
        }
    }
    if (!nxWatchdogOK() || !nxDoorbellsAvailable()) return false;
#else
    if (!armcpu_spi_attach) return false;
    int rc = 0;
    for (unsigned tries = 0;; ++tries) {  // The GIC driver may not have started yet.
        rc = armcpu_spi_attach(32 + kSpiIpcc, false, ipccIrq, nullptr, nullptr, nullptr);
        if (rc != kIOReturnNotReady || tries == 240) break;
        IOSleep(250);
    }
    if (rc) {fail(StDoorbells, rc); return false;}
    rc = armcpu_spi_attach(32 + kSpiRsc, false, rscIrq, nullptr, nullptr, nullptr);
    if (rc) native_adsp_stats[15] |= 0x80 << 16;
#endif
    const uint32_t enable[3] = {qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP)};
    for (uint32_t id : enable) {
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (!nxIpccExplicit()) {fail(StDoorbells, -ENOTSUP); return false;}
#endif
        wr(gIpcc, QCOM_IPCC_RECV_ENABLE, id);
    }
    gIrq = true;
    return true;
}

#if defined(NX729J_ADSP) && NX729J_ADSP
// QMP is shared with the AOP. Revalidate the descriptor before using a
// cached offset, including on the way out after a rejected receipt.
static bool nxQmpIdle() {
    const auto &q = gQmp;
    const auto r = q.ram;
    if (!r || q.state != QcomQmpOpen || q.ram_bytes != 0x400 || (q.box & 3) ||
        q.box < 0x3c || q.box >= q.ram_bytes || q.box_size < QCOM_QMP_MESSAGE + 4 ||
        q.box_size > q.ram_bytes - q.box || r[0] != 0x4d41494c || r[1] != 1 ||
        r[13] != q.box_size || r[14] != q.box) return false;
    for (unsigned i = 3; i <= 6; ++i)
        if (r[i] != 0xffff || r[i + 6] != 0xffff) return false;
    return r[13] == q.box_size && r[14] == q.box && r[q.box / 4] == 0;
}

// The worker records an AOP delivery watermark only for a completed 'on'
// transaction. A retained Open channel alone does not qualify.
static uint32_t nxLoadAopBase = UINT32_MAX;

// One already completed load_state transaction. ID zero is the AOP
// event; 0xffffffff means empty. Never infer the ID from GIC pending.
// After transfer, ArmCpu excludes the ordinary ISR until the level has
// deasserted. No lock, wait, allocation or GIC call inside service().
struct NxAopReceipt {
    uint32_t before, interrupts;
    uint32_t id = QCOM_IPCC_NONE;
    bool wrote = false;
    unsigned reads = 0;
    uint32_t route[5]{}; // ArmCpu check phase, reason, INTID, flags and stable masked value
    int result = 1; // not attempted
    unsigned aop = 0, empty = 0, post = 0;
    bool counted = false;
    bool sameHistory() const {
        return __atomic_load_n(&nxIpccAcks, __ATOMIC_ACQUIRE) == before &&
               __atomic_load_n(&nxIpccAopAcks, __ATOMIC_ACQUIRE) == before &&
               uint32_t(__atomic_load_n(&native_adsp_stats[2], __ATOMIC_ACQUIRE)) == interrupts;
    }
    bool owner() const {
        return nxStagedBoot() && nxIpccPrimed() && gIrq && nxIpccAttached &&
               nxWdogAttached && nxRscAttached && !nxVoteInFlight &&
               nxCompleted == StLoaded && native_adsp_stats[0] == StLoaded &&
               nxWatchdog.state() == nx_adsp::Watchdog::Attached && nx_touch_supply_ready() &&
               __atomic_load_n(&nxIpccPhase, __ATOMIC_ACQUIRE) == IpccLive &&
               sameHistory() && nxIpccExplicit();
    }
    bool stillDrained() const {
        // In mode 2 an AOP can consume the posted QMP message without
        // another interrupt. Require positive readback before the kick
        // and a completed transaction (Sending -> Open, length zero).
        // A masked pending bit alone never establishes either condition.
        const bool polled = before == nxLoadAopBase && nxAdaptiveClaim &&
                            gQmp.posted_bytes == QCOM_QMP_MESSAGE;
        return (before > nxLoadAopBase || polled) && before == interrupts &&
               !__atomic_load_n(&nxIpccEmpty, __ATOMIC_ACQUIRE) &&
               owner() && nxQmpIdle() && owner() &&
               !__atomic_load_n(&nxIpccEmpty, __ATOMIC_ACQUIRE) && sameHistory() && !nxBlocked();
    }
    bool peek() {
        if (wrote || !owner() || !nxQmpIdle() || !owner()) return false;
        id = rd(gIpcc, QCOM_IPCC_RECV_ID);
        ++reads;
        return owner();
    }
    static int service(void *opaque, bool commit) {
        auto &r = *static_cast<NxAopReceipt *>(opaque);
        // If masking hid Pending, require a clean one-to-one history of
        // AOP deliveries. Never treat a disappearing interrupt as an ACK.
        if (r.route[4] != 0x65u && (r.route[4] != 0x61u || r.interrupts != r.before ||
            __atomic_load_n(&nxIpccEmpty, __ATOMIC_ACQUIRE))) return -1;
        const uint32_t aop = qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);
        if (!commit) {
            if (r.reads || !r.peek()) return -1;
            if (r.id == aop) return 0;
            return r.route[4] == 0x61u && r.id == QCOM_IPCC_NONE && r.stillDrained() ? 0 : -1;
        }
        // A level can disappear on mask after the ISR has already
        // drained the mailbox. Never turn NONE into a synthetic ACK.
        // The next observation must agree across the full route check.
        if (r.reads != 1) return -1;
        if (r.id == QCOM_IPCC_NONE) {
            return r.route[4] == 0x61u && r.stillDrained() && r.peek() &&
                   r.id == QCOM_IPCC_NONE && r.stillDrained() ? 0 : -1;
        }
        if (r.id != aop || !r.peek() || r.id != aop || !nxQmpIdle() || !r.owner()) return -1;
        r.wrote = true;
        wr(gIpcc, QCOM_IPCC_RECV_CLEAR, r.id);
        if (!r.owner() || !nxQmpIdle() || !r.owner()) return -2;
        r.id = rd(gIpcc, QCOM_IPCC_RECV_ID);
        ++r.reads;
        if (r.id != QCOM_IPCC_NONE || !r.owner()) return -3;
        __atomic_fetch_add(&nxIpccAopAcks, 1u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&nxIpccAcks, 1u, __ATOMIC_RELEASE);
        r.counted = true;
        return 0;
    }
};

// This pass can authorize service of a known receipt, never PAS. A
// separate normal double scan is mandatory even after a successful ACK.
static int nxTryAopReceipt(NxAopReceipt &r) {
    using S = nx_adsp::IrqSurvey;
    if (!r.before || r.before == UINT32_MAX || !r.interrupts || !r.owner() ||
        !nxQmpIdle() || !nxRscHandoff.version) return -10;
    NxRscPeers peers{};
    if (!nxRscAvailable() || !peers.check(nxRscHandoff.irqEnable, NxRscPeers::Idle)) return -11;
    S a{}, b{};
    if (!nxScanIrqs(a, nxAuditAwake) || a.flags[0] != 0x63 ||
        a.flags[1] != 0x67 || a.flags[2] != 0x73) return -12;
    NxPdcSample pdc{};
    if (nxReadPdc6(pdc, false, nxAuditAwake) || pdc.version != nx_adsp::Pdc3::version ||
        pdc.config != nx_adsp::Pdc3::rising || pdc.bank != nx_adsp::Pdc3::bit ||
        !pdc.spiRead || pdc.spiWord != (UINT32_MAX ^ nx_adsp::Pdc6::spiMask)) return -13;
    if (!nxScanIrqs(b, nxAuditAwake) || !a.same(b) ||
        !peers.check(nxRscHandoff.irqEnable, NxRscPeers::Idle)) return -14;
    // Do not read RECV_ID concurrently with the ISR. Only the masked
    // callback may inspect it, after the distributor has drained.
    if (!r.owner() || !nxQmpIdle()) return -15;
    const int rc = armcpu_nx_ipcc_receipt(ipccIrq, NxAopReceipt::service, &r, &r.route);
    // Distinguish an absent load_state completion from a quiet poll
    // with no later AOP delivery. Neither permits an empty receipt.
    if (rc == -5 && r.route[4] == 0x61u && r.reads == 1 && !r.wrote && r.id == QCOM_IPCC_NONE) {
        if (nxLoadAopBase == UINT32_MAX) return -17;
        if (r.before == nxLoadAopBase && nxAdaptiveClaim && gQmp.posted_bytes != QCOM_QMP_MESSAGE) return -18;
        if (r.before < nxLoadAopBase || (r.before == nxLoadAopBase && !nxAdaptiveClaim)) return -16;
    }
    return rc;
}
// The kernel ring can wrap before SSH reconnects. Keep the pre-transfer
// counters distinct from changes observed through the final rescan. Only
// the reader formats text, never the locked callback or the PAS path.
static unsigned nxReceiptPublished;
static struct {
    NxAopReceipt receipt;
    uint32_t base;
    unsigned mode, posted, delta;
    bool passed;
} nxReceiptCache{};
static bool nxFinishReceipt(const NxAopReceipt &r, bool passed) {
    if (r.result > 0) return passed;
    unsigned idle = 0;
    if (!__atomic_compare_exchange_n(&nxReceiptPublished, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (passed) fail(StDoorbells, -EBUSY);
        return false;
    }
    const unsigned delta =
        (uint32_t(__atomic_load_n(&native_adsp_stats[2], __ATOMIC_ACQUIRE)) != r.interrupts ? 1u : 0u) |
        (__atomic_load_n(&nxIpccAopAcks, __ATOMIC_ACQUIRE) != r.aop + unsigned(r.counted) ? 2u : 0u) |
        (__atomic_load_n(&nxIpccEmpty, __ATOMIC_ACQUIRE) != r.empty ? 4u : 0u);
    if (passed && !r.wrote && delta) {
        fail(StDoorbells, -EBUSY);
        passed = false;
    }
    nxReceiptCache = {r, nxLoadAopBase, nxAdaptiveClaim ? 2u : 1u,
                      unsigned(gQmp.posted_bytes == QCOM_QMP_MESSAGE), delta, passed};
    __atomic_store_n(&nxReceiptPublished, 2u, __ATOMIC_RELEASE);
    return passed;
}
static int nxLoadSummary(char *buf, size_t bytes) {
    if (!buf || !bytes) return -EINVAL;
    buf[0] = 0;
    const unsigned state = __atomic_load_n(&nxReceiptPublished, __ATOMIC_ACQUIRE);
    if (state == 1) return -EBUSY;
    const auto &c = nxReceiptCache;
    const auto &r = c.receipt;
    const auto &route = r.route;
    const int n = state == 2 ? snprintf(buf, bytes,
        "load v=2 mode=%u receipt=%d phase=%u why=%u line=%u flags=%x masked=%x reads=%u wrote=%u"
        " base=%u posted=%u irq=%u aop=%u empty=%u gate=%s post=%x delta=%x",
        c.mode, r.result, route[0], route[1], route[2], route[3], route[4], r.reads, unsigned(r.wrote),
        c.base, c.posted, r.interrupts, r.aop, r.empty, c.passed ? "pass" : "stop", r.post, c.delta) :
        snprintf(buf, bytes, "load v=2 mode=%u receipt=none",
                 nxStagedBoot() ? (nxAdaptiveClaim ? 2u : 1u) : 0u);
    if (n <= 0 || size_t(n) >= bytes) {buf[0] = 0; return -EOVERFLOW;}
    return n;
}
static bool nxServiceReceipt(NxAopReceipt &receipt, bool &drained) {
    drained = false;
    receipt.aop = __atomic_load_n(&nxIpccAopAcks, __ATOMIC_ACQUIRE);
    receipt.empty = __atomic_load_n(&nxIpccEmpty, __ATOMIC_ACQUIRE);
    const int rc = receipt.result = nxTryAopReceipt(receipt);
    const auto &route = receipt.route;
    IOLog("NXADSP load mode=%u base=%u posted=%u completed=%u\n",
          nxAdaptiveClaim ? 2u : 1u, nxLoadAopBase, unsigned(gQmp.posted_bytes == QCOM_QMP_MESSAGE),
          unsigned(nxLoadAopBase != UINT32_MAX));
    IOLog("NXADSP route phase=%u why=%u line=%u flags=%x masked=%x reads=%u\n",
          route[0], route[1], route[2], route[3], route[4], receipt.reads);
    IOLog("NXADSP receipt rc=%d irq=%u/%u empty=%u aop=%u id=%x wrote=%u\n", rc, receipt.interrupts,
          unsigned(__atomic_load_n(&native_adsp_stats[2], __ATOMIC_ACQUIRE)),
          __atomic_load_n(&nxIpccEmpty, __ATOMIC_ACQUIRE),
          __atomic_load_n(&nxIpccAopAcks, __ATOMIC_ACQUIRE), receipt.id, unsigned(receipt.wrote));
    if (rc || receipt.id != QCOM_IPCC_NONE || route[0] != 5 || route[1] ||
        route[2] != 261 || route[3] != 0x63) return false;
    if (receipt.wrote) return receipt.reads == 3;
    drained = receipt.reads == 2 && route[4] == 0x61u && receipt.stillDrained();
    return drained;
}
static bool nxRecheckDrained(uint32_t acks, uint32_t irqs) {
    return NxAopReceipt{acks, irqs}.stillDrained();
}
#endif

int sendLoadState(bool enable = true) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    nxLoadAopBase = UINT32_MAX;
    if (!nxQmpIdle()) return QcomQmpBusy;
    const uint32_t aopBase = __atomic_load_n(&nxIpccAopAcks, __ATOMIC_ACQUIRE);
#endif
    const int sent = qcom_qmp_send(&gQmp, enable ? "{class: image, res: load_state, name: adsp, val: on}"
                                                : "{class: image, res: load_state, name: adsp, val: off}");
#if defined(NX729J_ADSP) && NX729J_ADSP
    // Busy leaves the channel Open. That state alone is not an acknowledgement.
    if (sent != QcomQmpSending) return sent < 0 ? sent : -5;
#else
    (void)sent;
#endif
    if (waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) {
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (!nxQmpIdle()) return QcomQmpBadDescriptor;
        if (enable) nxLoadAopBase = aopBase;
#endif
        return 0;
    }
#if !defined(NX729J_ADSP) || !NX729J_ADSP
    qcom_qmp_abandon(&gQmp);
#endif
    return -60;
}

// NX729J reads both images in place from the device's modem partition. Sheng
// also supports adsp-fw=DIR or two default firmware directories. Retry with
// growing pauses while UFS or the selected volume is still coming up.
int openPair(Image &dtb, Image &adsp, const char *source, char *path, size_t size) {
    const bool modem = !strcmp(source, "modem:");
    snprintf(path, size, modem ? "%sadsp_dtb" : "%s/adsp_dtb.mbn", source);
    int rc = openImage(dtb, path);
    if (rc) return rc;
    snprintf(path, size, modem ? "%sadsp" : "%s/adsp.mbn", source);
    if ((rc = openImage(adsp, path))) release(dtb);
    return rc;
}
int openFirmware(Image &dtb, Image &adsp, char *path, size_t size, const char *chosen) {
    static const uint32_t pauses[] = {1, 2, 4, 8, 16, 30, 30, 30};
#if defined(NX729J_ADSP) && NX729J_ADSP
    // The two signed images must come from the same local modem partition.
    if (chosen && strcmp(chosen, "modem:")) {
        snprintf(path, size, "NX729J requires modem:");
        return EINVAL;
    }
    const char *const sources[] = {"modem:"};
    const unsigned count = 1;
#else
    const char *sources[3] = {"modem:", "/private/var/firmware/qcom/sm8550/sheng", "/private/var/ngpu/fw"};
    const unsigned count = chosen ? 1 : 3;
    if (chosen) sources[0] = chosen;
#endif
    int rc = 0;
    for (unsigned i = 0;; ++i) {
        int first = 0;
        for (unsigned s = 0; s < count; ++s) {
            rc = openPair(dtb, adsp, sources[s], path, size);
            if (!rc) return 0;
            if (!s) first = rc;
            if (rc != ENOENT && rc != ENXIO && rc != EIO) return rc;  // found but unusable: no other source is tried
        }
        rc = first;  // the reason the first source failed is the one worth reporting
        if (i == sizeof pauses / sizeof pauses[0]) return rc;
        IOSleep(pauses[i] * 1000);
    }
}

// ---- failure recovery ----
#if defined(NX729J_ADSP) && NX729J_ADSP
bool nxPreflight(bool active);
bool nxCanLoad();
// Preserve a private baseline across the firmware reads and the entire
// pre-PAS sequence. Absence of activity is never a grant of ownership.
static NxAdspActivity nxBeforeLoad;
static QcomSmemPartition nxLoadPartition;
static bool nxSamePartition(const QcomSmemPartition &a, const QcomSmemPartition &b) {
    return a.host0 == b.host0 && a.host1 == b.host1 && a.offset == b.offset &&
           a.size == b.size && a.cacheline == b.cacheline;
}
// Unlike normal post-reset negotiation, a peer changing its layout or
// restart flags before PAS is evidence against taking over the channel.
struct NxSilentPeer {
    uint32_t input=0, bytes=0, features=0, counts=0, flags=0, slave=0;
    int slot=-1;
    bool same(const NxSilentPeer &x) const {
        return input==x.input && bytes==x.bytes && features==x.features &&
               counts==x.counts && flags==x.flags && slot==x.slot && slave==x.slave;
    }
    bool observe(const QcomSmem &s, const QcomSmemPartition &p) {
        *this={};
        for (unsigned pass=0;pass<2;++pass) {
            NxSilentPeer x{};
            const int rc=qcom_smem_find(&s,&p,kItemIn,&x.input,&x.bytes);
            if (rc!=QcomSmemMissing) {
                if (rc || (x.input&3u) || x.bytes<QCOM_SMP2P_ITEM_BYTES) return false;
                QcomSmp2p view{};
                view.in=reinterpret_cast<volatile uint32_t *>(s.base+x.input);
                if (qcom_smp2p_check_in(view.in,0,kRemotePid)) return false;
                x.features=view.in[1];
                x.counts=view.in[3];
                x.flags=view.in[4];
                x.slot=qcom_smp2p_unique_in(view.in,"slave-kernel",x.counts);
                if (x.slot<0 || x.flags==UINT32_MAX) return false;
                x.slave=qcom_smp2p_in_value(&view,x.slot);
            }
            if (pass && !same(x)) return false;
            *this=x;
        }
        return true;
    }
};
static NxSilentPeer nxLoadPeer;
static bool nxLoadBaseline(const QcomSmem &s) {
    nxBeforeLoad={};
    return !qcom_smem_partition(&s,QCOM_SMEM_HOST_APPS,kRemotePid,&nxLoadPartition) &&
           !nx_adsp_activity_sample(&s,&nxLoadPartition,&nxBeforeLoad) &&
           nxLoadPeer.observe(s,nxLoadPartition);
}
bool nxPrepareStart() {
    // A deferred launch already has a sample from before the WLAN handoff.
    if (!nxRscHandoff.version && !nxLoadBaseline(gSmem)) {
        fail(StSmp2p, QcomSmemCorrupt);
        return false;
    }
    __atomic_store_n(&nx_adsp_preflight[0], 1, __ATOMIC_RELEASE);
    if (!nxPreflight(true)) return false;
    // UFS readiness can take seconds. Refresh SMEM and the RSC immediately
    // before taking the mutex or changing any inherited item.
    if (const int rc = survey()) {fail(StSurveyed, rc); return false;}
    __atomic_store_n(&nx_rsc_sample, nxRscState(uint32_t(native_adsp_stats[6])), __ATOMIC_RELEASE);
    if ((native_adsp_stats[4] & 1) && native_adsp_stats[3] != 0) {fail(StFirmware, -114); return false;}
    if (!nxCanLoad() || !nxDoorbellsAvailable()) return false;
    // Both isolated and deferred profiles reach this point. An earlier
    // observation before loading the firmware cannot reserve the SPI.
    if (const int rc = nxCheckIrqs(0)) {fail(StDoorbells, rc); return false;}
    return true;
}
bool nxCanLoad() {
    if (!nxWatchdogOK()) return false;
    if (nxBlocked()) {fail(StDoorbells, -16); return false;}
    // A vote defers doorbells, and both image copies run synchronously.
    // Read the live inbound item even if no interrupt was serviced. Never
    // negotiate or acknowledge SMP2P here. Only an absent item or a valid
    // slave-kernel at zero is consistent with this DSP still being down.
    if (gSlave) {fail(StSmp2p, -114); return false;}
    NxAdspActivity current{};
    QcomSmemPartition live{};
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &live) ||
        !nxSamePartition(live, nxLoadPartition) || !nxSamePartition(live, gPart) ||
        nx_adsp_activity_sample(&gSmem, &live, &current)) {
        fail(StSmp2p, QcomSmemCorrupt);
        return false;
    }
    const int motion = nx_adsp_activity_compare(&nxBeforeLoad, &current);
    if (motion) {fail(StSmp2p, motion > 0 ? -114 : int(QcomSmemCorrupt)); return false;}
    NxSilentPeer peer{};
    if (!peer.observe(gSmem,live) ||
        (gP2p.in && (!peer.input || gP2p.in!=reinterpret_cast<volatile uint32_t *>(gSmem.base+peer.input)))) {
        fail(StSmp2p, QcomSmemCorrupt);
        return false;
    }
    native_adsp_stats[3] = peer.input ? int32_t(peer.slave) : -1;
    if (peer.slave || nxLoadPeer.slave) {fail(StSmp2p, -114); return false;}
    if (!peer.same(nxLoadPeer)) {fail(StSmp2p, QcomSmemCorrupt); return false;}
    return true;
}

// Final check before PAS1. An AOP ACK can be visible in shared memory
// before the IPCC handler has returned and the GIC has retired INTID261.
// Prefer normal delivery. One persistent, inactive 261 may use the
// narrowly scoped AOP receipt path. No vote or PAS call is retried.
static bool nxCheckFinalIrqs(NxAopReceipt &receipt) {
    NxIrqCheck first{};
    unsigned waits = 0;
    const uint32_t before = receipt.before, interrupts = receipt.interrupts;
    uint32_t baseline = before;
    bool pending = false, persistent = true, attempted = false, drained = false;
    for (;;) {
        NxIrqCheck check{};
        const uint32_t prior = __atomic_load_n(&nxIpccAcks, __ATOMIC_ACQUIRE);
        int rc = nxCheckIrqs(7, nullptr, 0, &check);
        if (attempted) receipt.post = check.flags[1];
        if (!waits) first = check;
        if ((!rc || check.busy) && (!nxIpccExplicit() ||
            nxWatchdog.state() != nx_adsp::Watchdog::Attached ||
            (nxStagedBoot() && !nx_touch_supply_ready()))) {
            check.step = NxIrqCheck::Owner;
            check.busy = false;
            rc = -EBUSY;
        }
        persistent = persistent && check.busy && check.step == NxIrqCheck::Match && check.flags[1] == 0x67;
        if (check.busy && nxStagedBoot() && waits < 6) {
            if (check.flags[1] & nx_adsp::IrqSurvey::Pending) {
                pending = true;
                baseline = prior;
            }
            IOSleep(1u << waits++);
            if (nxCanLoad()) continue;
            check.step = NxIrqCheck::Peer;
            rc = native_adsp_stats[1];
        } else if (persistent && nxStagedBoot() && waits == 6 && !attempted) {
            attempted = true;
            if (nxServiceReceipt(receipt, drained)) {
                if (!nxCanLoad()) return false;
                // Allow any late dispatch to surface outside ArmCpu's
                // registration lock. The loop still rescans all routes.
                if (drained && nxAdaptiveClaim) {
                    IOSleep(2);
                    if (!nxCanLoad()) return false;
                }
                continue;
            }
        }
        // Only the single rescan after two masked NONE samples may
        // retire a stale level without another ACK. No counter may move
        // on that path. A reasserted level still fails nxCheckIrqs.
        const uint32_t after = __atomic_load_n(&nxIpccAcks, __ATOMIC_ACQUIRE);
        if (!rc && waits) {
            bool settled = !pending || after != baseline;
            if (drained)
                settled = pending && prior == before && baseline == before && after == before &&
                          nxRecheckDrained(before, interrupts);
            if (!after || !settled) {
                check.step = NxIrqCheck::NoAck;
                rc = -EBUSY;
            }
        }
        if (rc || waits)
            IOLog("NXADSP gate rc=%d first=%u id=%u flags=%x/%x/%x waits=%u last=%u id=%u flags=%x/%x/%x ack=%u/%u\n",
                  rc, first.step, first.id, first.flags[0], first.flags[1], first.flags[2], waits,
                  check.step, check.id, check.flags[0], check.flags[1], check.flags[2], before, after);
        if (check.step == NxIrqCheck::Peer) return false; // preserve SMEM/IRQ error
        if (rc) {fail(StDoorbells, rc); return false;}
        // Check SMEM again after the PDC mappings, even on the fast path.
        if (!nxCanLoad()) return false;
        if (!nxIpccExplicit() || (drained && !nxRecheckDrained(before, interrupts))) {
            fail(StDoorbells, -EBUSY); return false;
        }
        return true;
    }
}

bool nxFinalIrqs() {
    NxAopReceipt receipt{__atomic_load_n(&nxIpccAcks, __ATOMIC_ACQUIRE),
                         uint32_t(__atomic_load_n(&native_adsp_stats[2], __ATOMIC_ACQUIRE))};
    const bool passed = nxCheckFinalIrqs(receipt);
    return nxFinishReceipt(receipt, passed);
}

// Stop only authenticated images, in reverse order. Do not drop power
// from an image that failed to stop or reuse a timed-out TCS. A pending
// load_state message is left intact, never abandoned or overwritten.
int nxReleasePower() {
    if (nxCompleted >= StStarted &&
        !scmOk(scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0))) return -StStarted;
    if (nxCompleted >= StDtb &&
        !scmOk(scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasDtb, 0, 0))) return -StDtb;
    if (nxVoteInFlight || (nxCompleted >= StRails && !gHandedOver && vote(0, 0))) return -StRails;
    if (nxCompleted >= StLoadState && sendLoadState(false)) return -StLoadState;
    return 0;
}
void nxStop() {
    const uint32_t pre = __atomic_load_n(&nxBlockedSpi, __ATOMIC_ACQUIRE);
    __atomic_store_n(&nxIpccPhase, IpccCleanup, __ATOMIC_RELEASE);
    nxWatchdog.beginCleanup();
    // ICENABLER is posted. A successful mask request alone does not prove
    // that a callback has retired or that it is safe to release the route.
    constexpr unsigned id = nx_adsp::Pdc6::intid;
    int masked = nxWdogAttached ? armcpu_spi_mask(id, true) : 0;
    nxBatteryStopped();
    gGlinkStarted = false;
    const int rc = nxReleasePower();
    __atomic_store_n(&nxIpccPhase, IpccPowerReturned, __ATOMIC_RELEASE);
    if (nxWdogAttached && !masked) {
        using S = nx_adsp::IrqSurvey;
        uint32_t flags = 0;
        uint64_t target = 0;
        if (armcpu_nx_adsp_irq(id, &flags, &target) ||
            flags != (S::Group1 | S::Registered | S::Boot | S::Edge)) masked = -EBUSY;
    }
    if (!masked) nxWatchdog.retire();
    // The platform registers handlers for the life of the kernel. Keep
    // their MMIO alive for a racing dispatch even after masking the SPI.
    if (nxRscAttached) (void)armcpu_spi_mask(32 + kSpiRsc, true);
    else unmap(gRsc);
    // Leave CONFIG explicit. The registration and mapping outlive this
    // worker. A late callback must not consume another mailbox message.
    __atomic_store_n(&nxIpccPhase, IpccRetired, __ATOMIC_RELEASE);
    __atomic_store_n(&nxIpccOwned, 0u, __ATOMIC_RELEASE);
    if (nxIpccAttached) (void)armcpu_spi_mask(32 + kSpiIpcc, true);
    else unmap(gIpcc);
    gIrq = false;
    gSmem = {}; gPart = {};
    unmap(gMutex); unmap(gAoss); unmap(gSmemW);
    release(gDtbImage); release(gAdspImage);
    const uint64_t fault = __atomic_load_n(&nxIpccFault, __ATOMIC_ACQUIRE);
    IOLog("NXADSP ipcc pre=%u phase=%u fault=%u id=%x ack=%u votes=%x\n",
          pre, unsigned(fault >> 40), unsigned((fault >> 32) & 255u), unsigned(fault),
          __atomic_load_n(&nxIpccAcks, __ATOMIC_ACQUIRE),
          unsigned(__atomic_load_n(&native_adsp_stats[15], __ATOMIC_ACQUIRE)));
    IOLog("NXADSP exit stage=%d err=%d last=%d cleanup=%d spi=%u watchdog=%u mask=%d\n",
          native_adsp_stats[0], native_adsp_stats[1], nxCompleted, rc,
          __atomic_load_n(&nxBlockedSpi, __ATOMIC_ACQUIRE), unsigned(nxWatchdog.state()), masked);
}
#endif

bool loadFailed(int step, int rc) {
    fail(step, rc);
#if !defined(NX729J_ADSP) || !NX729J_ADSP
    // Sheng's original cleanup. NX729J unwinds once at thread exit.
    if (step >= StReady) scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0);
    if (step >= StLoaded) scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasDtb, 0, 0);
    if (!gHandedOver) vote(0, 0);
    release(gDtbImage); release(gAdspImage);
#endif
    return false;
}

bool start() {
    char dir[80] = "";
    const bool chosen = PE_parse_boot_argn("adsp-fw", dir, sizeof dir) && dir[0];
    char path[112];
    Image &dtb = gDtbImage, &adsp = gAdspImage;
    int rc = openFirmware(dtb, adsp, path, sizeof path, chosen ? dir : nullptr);
    if (rc) {note("fw: ", path); fail(StFirmware, rc); return false;}
    native_adsp_stats[7] = (int32_t)(adsp.size >> 10);
    stage(StFirmware);
    if (native_adsp_stats[3] > 0) {fail(StFirmware, -114); release(dtb); release(adsp); return false;}  // running already: left alone

#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxPrepareStart()) return false;
#endif

    // Our SMP2P item, before the DSP starts (it looks for it at boot).
#if defined(NX729J_ADSP) && NX729J_ADSP
    volatile uint8_t *out = nullptr;
    if ((rc = nxOutputItem(kItemOut, QCOM_SMP2P_ITEM_BYTES, out))) {
        fail(StSmp2p, rc); release(dtb); release(adsp); return false;
    }
#else
    if ((rc = allocItem(kItemOut, QCOM_SMP2P_ITEM_BYTES))) {fail(StSmp2p, rc); release(dtb); release(adsp); return false;}
    volatile uint8_t *out = item(kItemOut, nullptr);
#endif
    qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(out), 0, kRemotePid);
    gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
    stage(StSmp2p);
    if (!attachIrqs()) {release(dtb); release(adsp); return false;}
    kickSmp2p();
    stage(StDoorbells);

    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAoss.va), 0x400, kickAop, nullptr);
    for (int phase = 0; phase < 4 && qcom_qmp_step(&gQmp) > 0 && gQmp.state != QcomQmpOpen; ++phase)
        waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen || gQmp.state < 0;});
    native_adsp_stats[5] = (native_adsp_stats[5] & ~0xff) | (gQmp.state & 0xff);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxCanLoad()) return false;
#endif
    if (gQmp.state != QcomQmpOpen) {fail(StLoadState, gQmp.state); release(dtb); release(adsp); return false;}
    if ((rc = sendLoadState())) {fail(StLoadState, rc); release(dtb); release(adsp); return false;}
    stage(StLoadState);

#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxCanLoad()) return false;
    const uint32_t lcx = uint32_t(nx_adsp_preflight[4]), lmx = uint32_t(nx_adsp_preflight[5]);
#else
    // A copy of the command database, held only while the levels are looked up (a static copy would sit in the kernel's __DATA).
    struct CmdDbCopy {uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(kCmdDbSize)); ~CmdDbCopy() {if (bytes) IOFreeData(bytes, kCmdDbSize);}} copy;
    uint8_t *const db = copy.bytes;
    uint32_t lcx = 0, lmx = 0;
    if (!db || !readCmdDb(db) || qcom_cmd_db_find(db, kCmdDbSize, "lcx.lvl", &gLcx) || qcom_cmd_db_find(db, kCmdDbSize, "lmx.lvl", &gLmx) ||
        qcom_rpmh_level_index(&gLcx, 0xffffffffu, &lcx) || qcom_rpmh_level_index(&gLmx, 0xffffffffu, &lmx)) {
        fail(StRails, -2); release(dtb); release(adsp); return false;
    }
#endif
    if ((rc = vote(lcx, lmx))) {fail(StRails, rc); release(dtb); release(adsp); return false;}
    stage(StRails);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxCanLoad()) return false;
#endif

    // The DSP's devicetree image first, as its own authenticated image, then the DSP image.
    if ((rc = authenticateHeader(dtb, kPasDtb, kDtbBase)) || (rc = loadSegments(dtb, kDtbBase, kDtbSize))) {
        return loadFailed(StDtb, rc);
    }
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxCanLoad()) return false;
#endif
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasDtb, 0, 0)))
        return loadFailed(StDtb, -3);
    stage(StDtb);
    if ((rc = authenticateHeader(adsp, kPasAdsp, kAdspBase)) || (rc = loadSegments(adsp, kAdspBase, kAdspSize))) {
        return loadFailed(StLoaded, rc);
    }
    stage(StLoaded);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxCanLoad() || !nxFinalIrqs()) return false;
    if (!nxWatchdog.beginStart()) {fail(StDoorbells, -EIO); return false;}
#endif
    const uint64_t began = mach_absolute_time();
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0))) {
        return loadFailed(StStarted, -3);
    }
    stage(StStarted);
#if defined(NX729J_ADSP) && NX729J_ADSP
    // Record PAS success before looking at an IRQ concurrent with reset.
    // Otherwise rollback could drop the rails beneath a running image.
    if (!nxWatchdog.started()) {fail(StStarted, -EIO); return false;}
    const bool ready = waitUntil(5000, [] {
        return nxWatchdog.tripped() || nxBlocked() || (gSlave & (kReady | kFatal)) != 0 || native_adsp_stats[0] < 0;
    });
#else
    const bool ready = waitUntil(5000, [] {return (gSlave & (kReady | kFatal)) != 0;});
#endif
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    native_adsp_stats[8] = (int32_t)(ns / 1000000);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (native_adsp_stats[0] < 0 || !nxWatchdogOK()) return false;
    if (nxBlocked()) {fail(StDoorbells, -16); return false;}
#endif
    if (!ready || (gSlave & kFatal)) {
        readCrashReason();
        return loadFailed(StReady, ready ? -5 : -60);
    }
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdog.ready()) {fail(StReady, -EIO); return false;}
#endif
    release(dtb);
    release(adsp);  // the metadata may go once the images are authenticated
    stage(StReady);
    return true;
}

bool startGlink() {
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (!nxWatchdogOK() || !nxWatchdog.allowClients()) return false;
    if (nxBlocked()) {fail(StDoorbells, -16); return false;}
    volatile uint8_t *desc = nullptr, *txf = nullptr;
    uint32_t size = 0;
    int rc = nxOutputItem(kItemGlinkDesc, 32, desc);
    if (!rc) rc = nxOutputItem(kItemGlinkTx, kGlinkFifo, txf, &size);
    if (rc) {fail(StGlink, rc); return false;}
#else
    int rc = allocItem(kItemGlinkDesc, 32);
    if (!rc) rc = allocItem(kItemGlinkTx, kGlinkFifo);
    uint32_t size = 0;
    volatile uint8_t *desc = item(kItemGlinkDesc, nullptr), *txf = item(kItemGlinkTx, &size);
    if (rc || !desc || !txf) {fail(StGlink, rc ? rc : -2); return false;}
#endif
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    // Descriptor words: our FIFO's tail and head, then the DSP's FIFO's tail and head.
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&gGlink, tx, rx, kickGlink, nullptr);
#if defined(NX729J_ADSP) && NX729J_ADSP
    unsigned adsp = 0, battery = 0;
    if (PE_parse_boot_argn("adsp", &adsp, sizeof adsp) && adsp == 2 &&
        PE_parse_boot_argn("battery", &battery, sizeof battery) && (battery == 1 || battery == 2)) {
        IOLock *lock = IOLockAlloc();
        if (!lock) {fail(StGlink, -12); return false;}
        __atomic_store_n(&nxBatteryLock, lock, __ATOMIC_RELEASE);
        const bool registered = gNxBattery.start(gGlink, sheng_qrtr_handle(), nxBatteryClock, adsp, battery);
        nxStoreBattery(registered ? nx_battery::Reading::capture(gNxBattery.report)
                                  : nx_battery::Reading{nx_battery::Sample::Stopped});
        if (nxStagedBoot() && (!registered || battery != 2)) {fail(StGlink, -EIO); return false;}
        if (registered && battery == 2 && !nxStagedBoot()) nx_battery_channel_registered();
        IOLog("NXBAT registered=%u\n", unsigned(registered));
    } else if (nxStagedBoot()) {fail(StGlink, -EINVAL); return false;}
#endif
    gGlinkStarted = true;
    applyClients();
    serviceGlink();
    return true;
}

#if defined(NX729J_ADSP) && NX729J_ADSP
} // namespace
#include "NxStagedLink.inc"
namespace {
// The modem: reader pins one FAT volume (modem_a, else modem_b), checks
// every declared piece size and provides the joined image. No VFS fallback.
// The time budget limits retries and new reads. An outstanding synchronous
// UFS operation still has to return through the storage driver's timeout.
struct NxRead { void *file; uint64_t deadline; };
int nxReadByte(void *context, uint64_t offset, void *to, size_t length) {
    const auto &r = *static_cast<const NxRead *>(context);
    if (mach_absolute_time() >= r.deadline) return ETIMEDOUT;
    return fileRead(r.file, offset, to, length);
}
int nxCheckImage(Image &image, const char *path, nx_adsp::Region region, uint64_t deadline, int32_t &kib, bool opened) {
    static const unsigned pauses[] = {250, 500, 1000, 2000, 4000, 4000};
    // For adsp=2 the already parsed pair stays open until PAS is finished.
    // adsp=3 retains its independent open/check/close for each image.
    for (unsigned attempt = 0; !opened; ++attempt) {
        if (mach_absolute_time() >= deadline) return ETIMEDOUT;
        const int rc = openImage(image, path);
        if (!rc) break;
        if (rc != ENXIO || attempt == sizeof pauses / sizeof pauses[0]) return rc;
        uint64_t wakeAt;
        clock_interval_to_deadline(pauses[attempt], kMillisecondScale, &wakeAt);
        if (wakeAt >= deadline) return ETIMEDOUT;
        IOSleep(pauses[attempt]);
    }
    NxRead input = {image.file, deadline};
    const int rc = nx_adsp::inspect(image.mdt, region, nxReadByte, &input);
    if (!opened) release(image);
    if (rc) return rc;
    if (mach_absolute_time() >= deadline) return ETIMEDOUT;
    kib = int32_t((qcom_mdt_span(&image.mdt) + 1023) / 1024);
    return 0;
}

int nxCheckRail(const uint8_t *db, const char *name, QcomRpmhResource &rail, int32_t &index) {
    const int rc = qcom_cmd_db_find(db, kCmdDbSize, name, &rail);
    if (rc) return rc;
    // Linux cmd_db_read_slave_id(), CMD_DB_HW_ARC.
    if (nx_wcn::checkEntry(db, kCmdDbSize, name, nx_wcn::Arc) ||
        !nx_wcn::uniqueAddress(db, kCmdDbSize, nx_wcn::Arc, rail.address)) return QcomRpmhCorrupt;
    // The active path uses index 0 to release its vote. Require an off
    // corner and at least one nonzero corner in nondecreasing order.
    if (rail.level_count < 2 || rail.levels[0] != 0) return QcomRpmhNoLevel;
    for (unsigned i = 1; i < rail.level_count; ++i)
        if (!rail.levels[i] || rail.levels[i] < rail.levels[i - 1]) return QcomRpmhCorrupt;
    uint32_t last = 0;
    if (qcom_rpmh_level_index(&rail, UINT32_MAX, &last) || !last) return QcomRpmhNoLevel;
    index = int32_t(last);
    return 0;
}

// Linux v6.18 clk-rpmh.c (bi_tcxo_div2), sm8550.dtsi (ADSP proxy
// domains, LPASS_PROC -> EBI1) and drivers/interconnect/qcom/sm8550.c.
// Parse one caller-owned copy without touching the router, live hardware
// or the wireless handoff. Active preflight must use its own fresh copy.
struct NxAdspInventory {
    int result[7];
    nx_adsp::Plan plan;
    nx_io::Plan ports;
    void inspect(const uint8_t *db) {
        constexpr const char *names[] = {"xo.lvl", "lcx.lvl", "lmx.lvl"};
        QcomRpmhResource rails[3] = {};
        int32_t index[3] = {-1, -1, -1};
        for (unsigned i = 0; i < 3; ++i) {
            QcomRpmhResource &resource = rails[i];
            // bi_tcxo_div2 uses xo.lvl with a fixed enable value (3).
            // Its ARC entry need not supply any voltage levels.
            int &rc = result[i];
            rc = i ? nxCheckRail(db, names[i], resource, index[i])
                   : qcom_cmd_db_find(db, kCmdDbSize, names[i], &resource);
            if (!i && !rc && (nx_wcn::checkEntry(db, kCmdDbSize, names[i], nx_wcn::Arc) ||
                !nx_wcn::uniqueAddress(db, kCmdDbSize, nx_wcn::Arc, resource.address)))
                rc = QcomRpmhCorrupt;
            plan.arcAddress[i] = rc ? 0 : resource.address;
        }
        plan.xo = result[0] ? -1 : nx_adsp::Plan::xoOn;
        for (unsigned i = 0; i < 2; ++i) {
            plan.vendor[i] = plan.maximum[i] = -1;
            if (!result[i + 1]) plan.rail(i, rails[i + 1], index[i + 1]);
        }
        // Keep low-domain LPASS profiles independent of the SCM path.
        // The sparse NX729J layout requires complete evidence for both.
        for (unsigned i = 0; i < nx_adsp::LinkCount; ++i) {
            const int rc = plan.inspectLink(db, kCmdDbSize, i);
            if (i <= nx_adsp::ACV) result[3 + i] = rc;
        }
        validateBoardDomains();
        ports.inspect(db,kCmdDbSize);
    }
    void validateBoardDomains() {
        using namespace nx_adsp;
        using Check = nx_wcn::BcmCheck;
        if (!plan.boardDomains()) return;
        for (unsigned i = 0; i < LinkCount; ++i) {
            const auto expected = (i == LP0 || i == ACV) ? Check::PreviewOnly : Check::Ok;
            if (plan.check[i] != expected) return;
        }
        // Validate packet boundaries, addresses and reply positions
        // using this copy of cmd-db. Never submit or infer a peer vote.
        constexpr unsigned paths[] = {Bandwidth::Lpass, Bandwidth::Scm, Bandwidth::Both};
        for (const unsigned path : paths) {
            Bandwidth bw{};
            if (Requests::preview(plan, path, bw) != Bandwidth::Ok) return;
        }
        plan.check[LP0] = plan.check[ACV] = Check::Ok;
        result[3 + LP0] = result[3 + ACV] = QcomRpmhOk;
    }
    const char *status(unsigned i) const {
        if (!result[i]) return "present";
        return result[i] == QcomRpmhMissing ? "missing" : "invalid";
    }
    int admissionError() const {
        int error = 0;
        for (int rc : result) {
            if (!rc) continue;
            if (rc != QcomRpmhMissing) return -EINVAL;
            error = -ENOENT;
        }
        return error;
    }
};

bool nxPreflight(bool active) {
    int32_t result[6] = {2, 0, -1, -1, -1, -1};
    auto record = [&](int failure, int rc) {
        if (rc && result[0] == 2) { result[0] = failure; result[1] = rc; }
    };
    uint64_t deadline;
    clock_interval_to_deadline(15000, kMillisecondScale, &deadline);
    record(-1, nxCheckImage(gDtbImage, "modem:adsp_dtb", nx_adsp::dtb, deadline, result[2], active));
    record(-2, nxCheckImage(gAdspImage, "modem:adsp", nx_adsp::dsp, deadline, result[3], active));
    auto *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    if (!db) record(-3, ENOMEM);
    else {
        if (!readCmdDb(db, kIOMapInhibitCache | kIOMapReadOnly)) record(-3, EIO);
        else {
            QcomRpmhResource lcx = {}, lmx = {};
            record(-4, nxCheckRail(db, "lcx.lvl", lcx, result[4]));
            record(-5, nxCheckRail(db, "lmx.lvl", lmx, result[5]));
            if (active && result[0] == 2) {
                // The isolated profile has no online handoff. In both
                // profiles the database can change during firmware I/O.
                // Recheck the same XO, ARC and LPASS requirements before
                // publishing the two addresses used by the worker.
                NxAdspInventory snapshot{};
                snapshot.inspect(db);
                record(-6, snapshot.admissionError());
                if (result[0] == 2) {gLcx = lcx; gLmx = lmx;}
            }
        }
        IOFreeData(db, kCmdDbSize);
    }
    for (unsigned i = 1; i < 6; ++i) __atomic_store_n(&nx_adsp_preflight[i], result[i], __ATOMIC_RELAXED);
    __atomic_store_n(&nx_adsp_preflight[0], result[0], __ATOMIC_RELEASE);
    IOLog("NXADSP preflight st=%d err=%d dtb_kib=%d dsp_kib=%d lcx=%d lmx=%d\n",
          result[0], result[1], result[2], result[3], result[4], result[5]);
    if (active && result[0] != 2) fail(result[0] <= -3 ? StRails : StFirmware, result[1]);
    return result[0] == 2;
}

// Automatic ADSP startup is isolated. WLAN's TCS0 and LPASS TCS1
// share IRQ_ENABLE. The online path below requires a separate handoff.
bool nxAdspIsolated() {
    unsigned value = 0;
    constexpr const char *disabled[] = {"wifi", "audio", "usb", "als", "sheng-video", "cam",
        "board-clock", "platform-sleep", "cpufreq", "dpu-scanout", "memory-outside"};
    for (const char *key : disabled)
        if (!PE_parse_boot_argn(key, &value, sizeof value) || value) return false;
    constexpr const char *conflicts[] = {"nx-dma", "nx-wcn-power", "nx-kiwi", "nx-acm", "nx-rails",
        "nx-lfw", "nx-rsc-owner", "bluetooth", "fingerprint", "keyboard", "backlight", "gpu-pool", "dp"};
    for (const char *key : conflicts)
        if (PE_parse_boot_argn(key, &value, sizeof value) && value) return false;
    if (!PE_parse_boot_argn("nx-touch", &value, sizeof value) || value != 2 ||
        !PE_parse_boot_argn("buttons", &value, sizeof value) || value != 2 ||
        !PE_parse_boot_argn("battery", &value, sizeof value) || (value != 1 && value != 2)) return false;
    return true;
}
bool nxWaitForTouch() {
    // HID starts later in native_legacy_display_late_probe. Wait on the
    // ADSP thread, never on the thread which must dispatch the HID probe.
    for (unsigned i = 0; i < 150; ++i) {
        if (nx_touch_supply_ready()) return true;
        IOSleep(100);
    }
    return nx_touch_supply_ready();
}
#endif

void adspThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "adsp");
    unsigned mode = 0;
    PE_parse_boot_argn("adsp", &mode, sizeof mode);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxStagedBoot() && mode != 2) {nxStagedAbort(); return;}
    if (mode == 3) {
        __atomic_store_n(&nx_adsp_preflight[0], 1, __ATOMIC_RELEASE);
        nxSurvey();
        nxPreflight(false);
        return;
    }
    if (mode == 1) {nxSurvey(); return;}
    if (mode != 2) return;
    if (!nxWaitForTouch()) {
        fail(StDoorbells, -60);
        if (nxStagedBoot()) nxStagedAbort();
        return;
    }
    // Every subsequent exit is a failure, including GLINK setup, an
    // asynchronous fatal notification, or a failed proxy handover.
    struct StopOnExit {
        ~StopOnExit() {
            if (nxStagedBoot()) nxStagedAbort();
            nxStop();
        }
    } stopOnExit;
#endif
    if (!mapWindow(gSmemW, kSmem, kSmemSize) || !mapWindow(gMutex, kMutex, 0x1000) ||
#if defined(NX729J_ADSP) && NX729J_ADSP
        (nxIpccPrimed() ? (!nxIpccAttached || !gIpcc.va) : !mapWindow(gIpcc, kIpcc, 0x1000)) ||
#else
        !mapWindow(gIpcc, kIpcc, 0x1000) ||
#endif
        !mapWindow(gAoss, kAoss, 0x1000) || !mapWindow(gRsc, kRscDrv, 0x10000)) {
        fail(StMapped, -12);
        return;
    }
    gSmem = {gSmemW.va, (uint32_t)kSmemSize};
    gLayout = qcom_rsc_layout(rd(gRsc, 0));
    stage(StMapped);
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (const int rc = survey()) {fail(StSurveyed, rc); return;}
#else
    survey();
#endif
    stage(StSurveyed);
    if (mode < 2 || !start()) return;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxStagedBoot()) {nxStagedWorker(); return;}
#endif
    if (!startGlink()) return;
    // A new manual request wakes the worker. Only outstanding transactions
    // need a short backstop when an intent or doorbell is delayed.
    for (;;) {
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (native_adsp_stats[0] < 0) return;
        if (const unsigned ms = gNxBattery.pollMs()) {service(waitEvents(ms) | kEvSend); continue;}
#endif
        const bool pending = pendingClients();
        service(waitEvents(pending ? 1000 : 3600u * 1000u) | (pending ? kEvSend : 0));
    }
}
}  // namespace

extern "C" ShengAdspChannel *sheng_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                                const ShengAdspClient *client, void *context) {
    if (!gClientLock || !name || !client || !intent_size || !intent_count || intent_count > QCOM_GLINK_MAX_LOCAL_INTENTS) return nullptr;
    uint8_t *storage = static_cast<uint8_t *>(IOMallocData((vm_size_t)intent_size * intent_count));
    Message *queue = static_cast<Message *>(IOMallocData(sizeof(Message) * kQueue));
    IOLockLock(gClientLock);
    ShengAdspChannel *c = gClientCount < kClients && storage && queue ? &gClients[gClientCount] : nullptr;
    if (c) {
        bzero(c, sizeof *c);
        strlcpy(c->name, name, sizeof c->name);
        c->intent_size = intent_size; c->intent_count = intent_count; c->initiator = initiator;
        c->client = *client; c->context = context; c->storage = storage; c->queue = queue;
        __atomic_store_n(&gClientCount, gClientCount + 1, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gClientLock);
    if (!c) {
        if (storage) IOFreeData(storage, (vm_size_t)intent_size * intent_count);
        if (queue) IOFreeData(queue, sizeof(Message) * kQueue);
        return nullptr;
    }
    wake(kEvSend);
    return c;
}

extern "C" int sheng_adsp_send(ShengAdspChannel *c, const void *data, uint32_t length) {
    if (!c || !data || !length) return -2;
    if (length > SHENG_ADSP_MAX_MESSAGE) return -1;
    IOLockLock(gClientLock);
    if (c->count == kQueue) {IOLockUnlock(gClientLock); return -1;}
    Message &m = c->queue[(c->head + c->count) % kQueue];
    memcpy(m.data, data, length);
    m.length = length;
    c->count++;
    IOLockUnlock(gClientLock);
    wake(kEvSend);
    return 0;
}

extern "C" void sheng_battery_probe(void) __attribute__((weak_import));

#if defined(NX729J_ADSP) && NX729J_ADSP
extern "C" int nx_load_text(char *buf, size_t bytes) {
    return nxLoadSummary(buf, bytes);
}
extern "C" uint64_t nx_battery_copy(nx_battery::Reading *out) {
    IOLock *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) { *out = {}; return nxBatteryClock(); }
    IOLockLock(lock);
    *out = nxBatteryReading;
    IOLockUnlock(lock);
    const auto now = nxBatteryClock();
    *out = out->fresh(now, nx_battery::Sample::validityMs);
    return now;
}

extern "C" int nx_battery_text(char *buf, size_t bytes) {
    nx_battery::Reading r{};
    nx_battery_copy(&r);
    if (r.status < 0)
        return snprintf(buf, bytes, "phase=%u percent=%d usb=%d details=0", r.phase, r.percent, r.usb);
    return snprintf(buf, bytes, "phase=%u percent=%d usb=%d details=1 status=%d uv=%d ua=%d decic=%d",
                    r.phase, r.percent, r.usb, r.status, r.uv, r.ua, r.deciC);
}

// Ordinary readers use the last report. An online handoff always inspects
// a fresh read-only copy before taking Wi-Fi resources. Serialize copies
// with refreshes so a report cannot mix results from two inspections.
static int nxAdspResources(NxAdspInventory &out, bool refresh) {
    static unsigned state; // 0 empty, 1 busy, 2 published
    // Aggregate initialization keeps the kernel path free of C++
    // local-static initialization helpers (__cxa_guard_*).
    static NxAdspInventory cache{};
    const unsigned previous = __atomic_exchange_n(&state, 1u, __ATOMIC_ACQ_REL);
    if (previous == 1) return -EBUSY;
    if (!previous || refresh) {
        auto *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
        int rc = -ENOMEM;
        if (db) {
            rc = readCmdDb(db, kIOMapInhibitCache | kIOMapReadOnly) ? 0 : -EIO;
            if (!rc) cache.inspect(db);
            IOFreeData(db, kCmdDbSize);
        }
        if (rc) {
            __atomic_store_n(&state, 0u, __ATOMIC_RELEASE);
            return rc;
        }
    }
    out = cache;
    __atomic_store_n(&state, 2u, __ATOMIC_RELEASE);
    return 0;
}

extern "C" int nx_io_plan_text(char *buf, size_t bytes) {
    if (!buf || !bytes) return -EINVAL;
    buf[0]=0;
    NxAdspInventory snapshot{};
    if (const int rc=nxAdspResources(snapshot,false)) return rc;
    const auto &p=snapshot.ports;
    const auto hs=p.preview(nx_io::Speed::High),ss=p.preview(nx_io::Speed::Super);
    char checks[nx_io::railCount+1]={};
    for (unsigned i=0;i<nx_io::railCount;++i) checks[i]=char('0'+unsigned(p.check[i]));
    const int n=snprintf(buf,bytes,"io=preview vrm=%02x bcm=%02x xo=%u mx=%d cx=%d mmcx=%d/%d/%d/%d "
                         "baseline=unknown applied=0 vrm_check=%s",p.vrm,p.bcm,unsigned(p.xo),p.mx,p.cx,
                         p.mmcx[0],p.mmcx[1],p.mmcx[2],p.mmcx[3],checks);
    if (n<=0 || size_t(n)>=bytes) {buf[0]=0;return -EOVERFLOW;}
    size_t pos=size_t(n);
    if (p.check[nx_io::Plan::l15b]==nx_io::RailCheck::Alias) {
        const int m=p.l15bFirst.describe(buf+pos,bytes-pos,snprintf);
        if (m<=0 || size_t(m)>=bytes-pos) {buf[0]=0;return -EOVERFLOW;}
        pos+=size_t(m);
    }
    if (!hs.valid || !ss.valid) return int(pos);
    for (unsigned i=0;i<nx_io::Count;++i) {
        const int m=snprintf(buf+pos,bytes-pos,"%s%s@%u=%u/%u,%u/%u",i ? " " : "\n",
                             nx_io::links[i],unsigned(p.info[i].vcd),unsigned(hs.row[i].x),
                             unsigned(hs.row[i].y),unsigned(ss.row[i].x),unsigned(ss.row[i].y));
        if (m<=0 || size_t(m)>=bytes-pos) {buf[0]=0;return -EOVERFLOW;}
        pos+=size_t(m);
    }
    return int(pos);
}

extern "C" int nx_battery_db_text(char *buf, size_t bytes) {
    NxAdspInventory snapshot{};
    if (const int rc = nxAdspResources(snapshot, false)) return rc;
    return snprintf(buf, bytes, "cmd_db=inventory xo.lvl=%s lcx.lvl=%s lmx.lvl=%s "
                    "LP0=%s SH0=%s MC0=%s ACV=%s power=unknown pdc6=unchecked",
                    snapshot.status(0), snapshot.status(1), snapshot.status(2), snapshot.status(3),
                    snapshot.status(4), snapshot.status(5), snapshot.status(6));
}

extern "C" int nx_battery_plan_text(char *buf, size_t bytes) {
    NxAdspInventory snapshot{};
    if (const int rc = nxAdspResources(snapshot, false)) return rc;
    const auto &p = snapshot.plan;
    const auto *b = p.link;
    char codes[nx_adsp::LinkCount + 1] = {};
    for (unsigned i = 0; i < nx_adsp::LinkCount; ++i) codes[i] = char('0' + unsigned(p.check[i]));
    return snprintf(buf, bytes, "cmd_db=plan xo=%d lcx=%d/%d lmx=%d/%d applied=0 bcm=%s\n"
                    "LP0=%d@%d SH0=%d@%d MC0=%d@%d ACV=%d@%d CE0=%d@%d SN3=%d@%d SN0=%d@%d SH1=%d@%d",
                    p.xo, p.vendor[0], p.maximum[0], p.vendor[1], p.maximum[1], codes,
                    b[0].y, b[0].vcd, b[1].y, b[1].vcd, b[2].y, b[2].vcd, b[3].y, b[3].vcd,
                    b[4].y, b[4].vcd, b[5].y, b[5].vcd, b[6].y, b[6].vcd, b[7].y, b[7].vcd);
}

extern "C" int nx_battery_bw_text(char *buf, size_t bytes) {
    if (!buf || !bytes) return -EINVAL;
    NxAdspInventory snapshot{};
    if (const int rc = nxAdspResources(snapshot, false)) return rc;
    using Schedule = nx_adsp::Bandwidth;
    int n = snprintf(buf, bytes, "bandwidth=preview slots=%u baseline=unknown applied=0", Schedule::capacity);
    if (n <= 0 || size_t(n) >= bytes) return -EOVERFLOW;
    size_t pos = size_t(n);
    constexpr Schedule::Client clients[] = {Schedule::Lpass, Schedule::Scm, Schedule::Both};
    for (const auto who : clients) {
        Schedule bw{};
        const int rc = nx_adsp::Requests::preview(snapshot.plan, who, bw);
        const char *name = who == Schedule::Lpass ? "lpass" : who == Schedule::Scm ? "scm" : "both";
        n = snprintf(buf + pos, bytes - pos, "\n%s rc=%d count=%u domains=%u batches=%u max=%u commit=%02x end=%02x",
                     name, rc, bw.count, bw.domains, bw.batches, bw.maxGroup, bw.commitMask, bw.endMask);
        if (n <= 0 || size_t(n) >= bytes - pos) return -EOVERFLOW;
        pos += size_t(n);
    }
    return int(pos);
}
#endif

static int launchAdsp(unsigned mode, bool clients) {
    if (clients) gClientLock = IOLockAlloc();
    if (clients && gClientLock && mode >= 2) {
        sheng_qrtr_start();  // the router link registers before the DSP can open it
        // Sheng registers its full power source here. NX729J registers its
        // optional PMIC snapshot in startGlink before the first poll.
        if (sheng_battery_probe) sheng_battery_probe();
    }
    thread_t thread = nullptr;
    if ((clients && !gClientLock) || kernel_thread_start(adspThread, nullptr, &thread) != KERN_SUCCESS) {
        fail(StMapped, -7);
        return -ENOMEM;
    }
    thread_deallocate(thread);
    return 0;
}

#if defined(NX729J_ADSP) && NX729J_ADSP
// Reads only observe a cached gate. The privileged write is accepted once,
// and only after the explicit online menu entry armed it. A refused claim
// does not touch the DSP. A successful claim lasts until reboot even if
// creating the ADSP thread fails.
static unsigned nxOnlineState;
#include "NxAdspAudit.inc"
// A separate administrator action can prepare the APSS mailbox with DSP
// off, even if PDC6 is not yet usable. Do not enable the GIC line, access
// RECV_ID, change RX masks, ring a peer or take the Wi-Fi power handoff.
// Once reservation starts, GIC configuration may already have changed.
// A failed registration or postcondition is terminal until reboot. Retain
// the mapping for the callback only if registration actually succeeded.
extern "C" int nx_ipcc_claim(int request) {
    if (!request) return int(__atomic_load_n(&nxIpccTrial, __ATOMIC_ACQUIRE));
    if (request != 1) return -EINVAL;
    NxAuditLease guard;
    unsigned gate = 0;
    if (const int rc = nxAuditGate(guard, gate)) return rc;
    if (gate != 1) return -ENOTSUP;
    if (__atomic_load_n(&nxIpccTrial, __ATOMIC_ACQUIRE) || nxIpccAttached || gIpcc.va) return -EALREADY;
    // Serialize with the one-shot DSP start before any writable mapping.
    unsigned armed = 1;
    if (!__atomic_compare_exchange_n(&nxOnlineState, &armed, 2u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return -EBUSY;
    __atomic_store_n(&nxIpccTrial, 1u, __ATOMIC_RELEASE);
    bool attempted = false;
    auto finish = [&](int rc) {
        const bool quarantine = rc && attempted;
        if (rc && !nxIpccAttached) unmap(gIpcc);
        __atomic_store_n(&nxIpccTrial, rc ? (quarantine ? 3u : 0u) : 2u, __ATOMIC_RELEASE);
        __atomic_store_n(&nxOnlineState, quarantine ? 4u : 1u, __ATOMIC_RELEASE);
        return rc;
    };
    const auto ready = []() {
        return nxAuditStillReady(2) && !nxBlocked() && !nxWatchdog.tripped();
    };
    nx_adsp::IrqSurvey before{}, check{};
    if (!nxScanIrqs(before, ready) || !before.clear()) return finish(-EBUSY);
    uint32_t cfg = UINT32_MAX;
    if (const int rc = nxIpccPreflight(ready, &cfg)) return finish(rc);
    if (!ready() || !mapWindow(gIpcc, kIpcc, 0x1000)) return finish(-EIO);
    uint32_t mode;
    if (!ready() || !nxIpccStable(mode) || mode != cfg ||
        !nxScanIrqs(check, ready) || !before.same(check)) return finish(-EBUSY);
    attempted = true;
    if (const int rc = armcpu_nx_adsp_reserve(32 + kSpiIpcc, ipccIrq)) return finish(rc);
    nxIpccAttached = true;
    auto held = [&](uint32_t expected) {
        nx_adsp::IrqSurvey s{};
        return nxScanIrqs(s, ready) && s.matches(2, 2) &&
               s.flags[0] == before.flags[0] && s.routes[0] == before.routes[0] &&
               s.flags[2] == before.flags[2] && s.routes[2] == before.routes[2] &&
               nxIpccStable(mode) && mode == expected && ready();
    };
    if (!held(cfg) || !held(cfg)) return finish(-EBUSY);
    const uint32_t explicitMode = cfg & ~QCOM_IPCC_CLEAR_ON_RECV_RD;
    if (explicitMode != cfg) wr(gIpcc, QCOM_IPCC_CONFIG, explicitMode);
    if (!held(explicitMode) || !held(explicitMode)) return finish(-EIO);
    nxIpccTrialMode = explicitMode;
    return finish(0);
}

// Optional last step for the measured 3.0.0 reset state only. Compare the
// A17 SPI word across a masked GIC configuration change. No PDC programming,
// pending-bit clear, unmask, peer notification or PAS call. A registered
// parent is retained; this experiment deliberately blocks DSP start until
// reboot even if the SPI bit moves. A matching change cannot prove ownership.
static unsigned nxParentTrial;
static uint32_t nxParentBank;
static nx_adsp::IrqSurvey nxParentLines;
extern "C" int nx_pdc_parent(int request) {
    using Pin = nx_adsp::Pdc6;
    if (!request) return int(__atomic_load_n(&nxParentTrial, __ATOMIC_ACQUIRE));
    if (request != 1) return -EINVAL;
    NxAuditLease guard;
    unsigned gate = 0;
    if (const int rc = nxAuditGate(guard, gate)) return rc;
    if (gate != 1 || !nxIpccPrimed() || !nxIpccAttached || !gIpcc.va) return -ENOTSUP;
    if (__atomic_load_n(&nxParentTrial, __ATOMIC_ACQUIRE) || nxWdogAttached) return -EALREADY;
    unsigned armed = 1;
    if (!__atomic_compare_exchange_n(&nxOnlineState, &armed, 2u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return -EBUSY;
    __atomic_store_n(&nxParentTrial, 1u, __ATOMIC_RELEASE);
    const auto finish = [](unsigned result, int rc) {
        __atomic_store_n(&nxParentTrial, result, __ATOMIC_RELEASE);
        __atomic_store_n(&nxOnlineState, result ? 4u : 1u, __ATOMIC_RELEASE);
        return rc;
    };
    const auto ready = []() {
        return nxAuditStillReady(2) && !nxBlocked() && !nxWatchdog.tripped();
    };
    nx_adsp::IrqSurvey initial{};
    if (!nxScanIrqs(initial, ready) || !initial.matches(2,2) ||
        initial.flags[2] != (nx_adsp::IrqSurvey::Group1 | nx_adsp::IrqSurvey::Boot))
        return finish(0, -EBUSY);
    const auto unchanged = [&](bool reserved) {
        uint32_t mode;
        nx_adsp::IrqSurvey check{};
        if (!nxScanIrqs(check, ready) || !nxIpccStable(mode) || mode != nxIpccTrialMode ||
            (mode & QCOM_IPCC_CLEAR_ON_RECV_RD) || !ready()) return false;
        if (reserved) {
            if (!check.matches(6,6)) return false;
            check.flags[2] = initial.flags[2];
        }
        return initial.same(check);
    };
    uint32_t bank = UINT32_MAX, after = 0;
    const auto sample = [&](bool reserved) {
        NxPdcSample p{};
        if (!unchanged(reserved)) return false;
        const int rc = nxReadPdc6(p, true, ready);
        if (!p.spiRead || (rc && !(rc == -EIO && p.spiWord == UINT32_MAX)) ||
            !nx_adsp::Pdc3::candidate(p.version, p.config, p.bank) ||
            !unchanged(reserved)) return false;
        if (bank == UINT32_MAX) bank = p.bank;
        if (p.bank != bank) return false;
        if (!reserved) return p.spiWord == UINT32_MAX;
        if (p.spiWord != UINT32_MAX && p.spiWord != (UINT32_MAX ^ Pin::spiMask)) return false;
        if (!after) after = p.spiWord;
        return after == p.spiWord;
    };
    if (!sample(false) || !sample(false)) return finish(0, -EBUSY);
    // ArmCpu may have changed ICFGR before rejecting a reservation. Do not
    // retry or allow a DSP start in this boot after attempting this call.
    if (const int rc = armcpu_nx_adsp_reserve(Pin::intid, nxWatchdogIrq)) return finish(4, rc);
    nxWdogAttached = true;
    if (!sample(true) || !sample(true)) return finish(4, -EIO);
    nxParentBank = bank;
    nxParentLines = initial;
    nxParentLines.flags[2] |= nx_adsp::IrqSurvey::Registered | nx_adsp::IrqSurvey::Edge;
    return finish(after == UINT32_MAX ? 2u : 3u, 0);
}

#include "NxPdcDirect.inc"

static int nxClaimAndLaunch(bool staged);
extern "C" int nx_battery_request(int start) {
    if (!start) return int(__atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE));
    if (start != 1) return -EINVAL;
    unsigned armed = 1;
    if (!__atomic_compare_exchange_n(&nxOnlineState, &armed, 2u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return armed ? -EALREADY : -ENOTSUP;
    NxAuditLease guard;
    if (!guard.acquired) {
        __atomic_store_n(&nxOnlineState, 1u, __ATOMIC_RELEASE);
        return -EBUSY;
    }
    return nxClaimAndLaunch(false);
}

// Only a new explicit administrator request may cross the diagnostic
// boundary. State 4 alone includes failed trials and is never sufficient.
extern "C" int nx_adsp_start(int request) {
    const unsigned state = __atomic_load_n(&nxStagedState, __ATOMIC_ACQUIRE);
    if (!request) {
        if (state) return int(state);
        return nx_pdc_enable(0)==2 && __atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE)==4 ? 1 : 0;
    }
    if (request!=1 && request!=2) return -EINVAL;
    if (state) return -EALREADY;
    NxAuditLease guard;
    if (!guard.acquired) return -EBUSY;
    if (__atomic_load_n(&nxStagedState, __ATOMIC_ACQUIRE)) return -EALREADY;
    if (nx_pdc_enable(0)!=2 || !nxAuditStillReady(4) || !nx_online::allowed() ||
        !nxIpccPrimed() || !nxIpccAttached || !nxWdogAttached || nxRscAttached ||
        !gIpcc.va || nxRscHandoff.version || nxWatchdog.state()!=nx_adsp::Watchdog::Unchecked ||
        !nxEnabledRouteReady()) return -EBUSY;
    unsigned held = 4;
    if (!__atomic_compare_exchange_n(&nxOnlineState, &held, 2u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return -EBUSY;
    __atomic_store_n(&nxStagedState, 2u, __ATOMIC_RELEASE);
    nxAdaptiveClaim = request == 2;
    __atomic_store_n(&nxStagedClaim, true, __ATOMIC_RELEASE);
    const int rc = nxClaimAndLaunch(true);
    if (rc) nxStagedResult(false);
    return rc;
}

// Both callers own NxAuditLease and state 2. The legacy profile can retry
// a transient preflight error. A staged handoff is terminal on any error.
static int nxClaimAndLaunch(bool staged) {
    const unsigned refused = staged ? 4u : 1u;
    if (!nx_online::allowed() || native_adsp_stats[0]) {
        __atomic_store_n(&nxOnlineState, 4u, __ATOMIC_RELEASE);
        return -EINVAL;
    }
    NxAdspInventory resources{};
    const int check = nxAuditAwake() && nx_touch_supply_ready() ? nxAdspResources(resources, true) : -EAGAIN;
    if (check) {
        __atomic_store_n(&nxOnlineState, refused, __ATOMIC_RELEASE);
        return check;
    }
    if (const int error = resources.admissionError()) {
        fail(StRails, error);
        __atomic_store_n(&nxOnlineState, 4u, __ATOMIC_RELEASE);
        return error;
    }
    // Discard a previous diagnostic snapshot. Refuse a busy or hidden
    // line before sealing the other clients' power requests.
    if (const int irq = nxCheckIrqs(0)) {
        __atomic_store_n(&nxOnlineState, refused, __ATOMIC_RELEASE);
        return irq;
    }
    // Pin the complete current configuration before sealing WLAN. A
    // successful standalone claim must still match its saved mode.
    uint32_t inherited = UINT32_MAX;
    const int mailbox = nxIpccPreflight([] {
        return nxAuditAwake() && nx_touch_supply_ready() && !native_adsp_stats[0];
    }, &inherited);
    if (mailbox || (nxIpccPrimed() && inherited != nxIpccTrialMode)) {
        __atomic_store_n(&nxOnlineState, refused, __ATOMIC_RELEASE);
        return mailbox ? mailbox : -EBUSY;
    }
    if (!nxAuditAwake() || !nx_touch_supply_ready()) {
        __atomic_store_n(&nxOnlineState, refused, __ATOMIC_RELEASE);
        return -EBUSY;
    }
    // Detect a nonzero or malformed peer before consuming WLAN's one
    // handoff. Preserve this baseline for the worker's pre-write checks.
    {
        NxDirectWindow memory{};
        if (!mapWindow(memory.w,kSmem,kSmemSize,kIOMapInhibitCache|kIOMapReadOnly) ||
            !memory.w.map || memory.w.map->getLength()!=kSmemSize || !nxAuditStillReady(2) ||
            !nxLoadBaseline({memory.w.va,uint32_t(kSmemSize)}) || nxLoadPeer.slave) {
            __atomic_store_n(&nxOnlineState, refused, __ATOMIC_RELEASE);
            return -EBUSY;
        }
    }
    if (!nxAuditStillReady(2) || (staged &&
        (!nxSamePartition(nxLoadPartition, nxPinPrevious.part) || !nxLoadPeer.same(nxPinPrevious) ||
         nx_adsp_activity_compare(&nxPinPrevious.activity, &nxBeforeLoad) ||
         nxBlocked() || nxWatchdog.tripped() || nxCheckIrqs(0)))) {
        __atomic_store_n(&nxOnlineState, refused, __ATOMIC_RELEASE);
        return -EBUSY;
    }
    const int claim = nx_wifi_adsp_claim(&nxRscHandoff);
    if (claim) {
        __atomic_store_n(&nxOnlineState, claim == -EALREADY ? 4u : refused, __ATOMIC_RELEASE);
        return claim;
    }
    if (!nxRscHandoff.version) {
        __atomic_store_n(&nxOnlineState, 4u, __ATOMIC_RELEASE);
        return -EIO;
    }
    nxIpccInherited = inherited;
    const int rc = launchAdsp(2, true);
    __atomic_store_n(&nxOnlineState, rc ? 4u : 3u, __ATOMIC_RELEASE);
    return rc;
}
#endif

extern "C" void sheng_adsp_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("adsp", &mode, sizeof mode) || !mode || native_adsp_stats[0]) return;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (mode > 3) return;
    const bool clients = mode == 2;
    if (clients && nx_online::selected()) {
        if (!nx_online::allowed()) {fail(StDoorbells, -22); return;}
        unsigned off = 0;
        (void)__atomic_compare_exchange_n(&nxOnlineState, &off, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return;
    }
    if (clients && !nxAdspIsolated()) {fail(StDoorbells, -22); return;}
#else
    const bool clients = true;
#endif
    (void)launchAdsp(mode, clients);
}
