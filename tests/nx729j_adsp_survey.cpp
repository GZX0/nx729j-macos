// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test the board survey with simulated device mappings. Nothing starts a DSP.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NxAdspLayout.h"
#include "NxAdspPlan.h"
#include "NxAdspBandwidth.h"
#include "NxAdspRequests.h"
#include "NxIoPlan.h"
#include "NxAdspAudit.h"
#include "NxAdspActivity.h"
#include "NxBatteryState.h"
#include "NxSocInfo.h"
#include "NxPdc3.h"
#include "NxWcnRails.h"
#include "QcomRpmh.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "QcomQmp.h"
#include "QcomScm.h"
#include "NxSurveyConstants.inc"

using IOOptionBits = unsigned;
constexpr IOOptionBits kIOMapInhibitCache = 1, kIOMapReadOnly = 2;
struct Map { unsigned length=kSmemSize; unsigned getLength() const { return length; } } socMap;
struct Window { volatile uint8_t *va; Map *map; };
unsigned socReads, sleepAt, changeWord, changeAt;
bool awake=true;
bool touchSeen;
static unsigned observed, interruptAfter;
static bool loseTouch;
static void observeAccess() {
    if (!interruptAfter) return;
    assert(awake && touchSeen && observed<interruptAfter);
    if (++observed==interruptAfter) {
        if (loseTouch) touchSeen=false;
        else awake=false;
    }
}
bool nxAuditAwake() { return awake; }
static bool thermalBusy=false;
bool nx_ac_awake() { return awake && !thermalBusy; }
Window gSmemW, gAoss, gRsc, gMutex, gIpcc;
QcomSmem gSmem;
QcomSmemPartition gPart;
int32_t native_adsp_stats[16];
int32_t nx_rsc_sample = -1;
int32_t nx_adsp_preflight[6] = {0, 0, -1, -1, -1, -1};
void stage(int n) { native_adsp_stats[0] = n; }
void fail(int n, int err) { stage(-n); native_adsp_stats[1] = err; }
uint32_t smem[kSmemSize / 4], aoss[0x400 / 4], rsc[0x1000 / 4];
alignas(uint32_t) uint8_t dbBytes[kCmdDbSize];
unsigned mode, maps, releases, failAt, logs, threads, tcsReads, opens, allocated;
char logLine[160];
static bool requestDuringRead;
static uint32_t auditRsc[0x2000 / 4];
static uint32_t pdcVer, pdcCfg, pdcBank;
static uint32_t irqParam, otherSpi;
static uint32_t mixedA, mixedB, fullNeighbor;
static bool spiMapped, spiGuarded;
static unsigned spiWrites, spiFault;
static unsigned bankGuards, bankFault, bankMaps, bankWrites;
extern uint64_t now;
static unsigned pinWrites, pinFault;
static bool pinMap;
static uint32_t spiCfg, spiReads, spiChange;
static unsigned pdcReads, flipAt;
static unsigned auditCalls, auditReads, irqFault, irqConflict, changedAt;
static uint32_t ipccConfig;
static unsigned mailboxReads, mailboxChange;
static bool nxIpccAttached, pendingOnReserve, refuseReserve, staleConfig;
static unsigned configWrites, reservations;
static bool nxWdogAttached, nxRscAttached;
static unsigned parentFault, parentRequests;
static bool requestDuringAudit;
static bool mockAttached;
extern "C" int nx_battery_request(int);
extern "C" int nx_pdc_enable(int);
extern "C" int armcpu_nx_adsp_irq(uint32_t id, uint32_t *flags, uint64_t *route) {
    assert(!spiGuarded); // The registration lock is non-recursive.
    assert(id == 37 || id == 261 || id == 518);
    observeAccess();
    ++auditCalls;
    if (requestDuringAudit) assert(nx_battery_request(1) == -EBUSY);
    if (irqFault == id) return -2;
    *flags = mockAttached ? (id == 518 ? 0x73 : 0x63) : 0x60;
    if (id == 261 && nxIpccAttached) *flags = pendingOnReserve ? 0x65 : 0x61;
    if (id == 518 && nxWdogAttached) *flags = parentFault==3 ? 0x75 : 0x71;
    if (irqConflict == id) *flags = 0x60 | 2;
    if (irqConflict == id + 1000) *flags = 0;
    *route = changedAt == auditCalls ? 1u : 0u;
    return 0;
}

bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits flags = kIOMapInhibitCache) {
    const bool claim = &w == &gIpcc && base == kIpcc && size == 0x1000;
    const bool pin=base==0xb220000 && size==0x2000 && flags==kIOMapInhibitCache;
    const bool spi=base==0x174000f0 && size==0x64 && flags==kIOMapInhibitCache;
    if (spi) {
        assert(!nx_pdc_enable(0));
        assert(nxWdogAttached && nxIpccAttached && pdcCfg==6 && !pdcBank && nx_battery_request(0)==4);
        spiMapped=true;
    }
    if (pin) {
        assert(nxWdogAttached && nxIpccAttached && nx_battery_request(0)==4);
        if (nx_pdc_enable(0)) {
            assert(nx_pdc_enable(0)==1 && ++bankMaps==1 && bankGuards==1);
            assert(!pdcBank && pdcCfg==6 && spiWrites==1 && spiCfg==0xffffffbf);
        } else pinMap=true;
    }
    assert(flags == (claim || pin || spi ? kIOMapInhibitCache : kIOMapInhibitCache | kIOMapReadOnly));
    if (++maps == failAt) return false;
    if (claim) w.va = reinterpret_cast<uint8_t *>(&ipccConfig);
    else if (&w == &gSmemW && base == 0x81d00000 && size == sizeof smem) w.va = reinterpret_cast<uint8_t *>(smem);
    else if (base==kSmem && size==sizeof smem) {
        w.va=reinterpret_cast<uint8_t *>(smem);
        w.map=&socMap;
    }
    else if (&w == &gAoss && base == 0xc300000 && size == sizeof aoss) w.va = reinterpret_cast<uint8_t *>(aoss);
    else if (&w == &gRsc && base == 0x17a20000 && size == sizeof rsc) w.va = reinterpret_cast<uint8_t *>(rsc);
    else if (&w != &gRsc && base == 0x17a20000 && size == sizeof auditRsc) w.va = reinterpret_cast<uint8_t *>(auditRsc);
    else if (base == kIpcc && size == 0x1000 && &w != &gIpcc) w.va = reinterpret_cast<uint8_t *>(&ipccConfig);
    else if (base == 0xb220000 && size == 0x2000) w.va = reinterpret_cast<uint8_t *>(&pdcVer);
    else if (base == 0x174000f0 && size == 0x64) w.va = reinterpret_cast<uint8_t *>(&spiCfg);
    else if ((mode == 3 || mode == 2) && base == 0x81c60000 && size == sizeof dbBytes) {
        if (requestDuringRead)
            assert(nx_battery_request(1) == -EBUSY && nx_battery_request(0) == 1);
        w.va = dbBytes;
    }
    else abort();
    return true;
}
void unmap(Window &w) {
    if (w.va) ++releases;
    w = {};
}
uint32_t rd(const Window &w, uint64_t at) {
    observeAccess();
    if (w.va == reinterpret_cast<uint8_t *>(&ipccConfig)) {
        assert(at == QCOM_IPCC_CONFIG);
        return ipccConfig ^ (++mailboxReads == mailboxChange ? 2u : 0u);
    }
    if (w.va==reinterpret_cast<uint8_t *>(&spiCfg)) {
        if (at!=0x3c) {
            assert(nxWdogAttached && (at==4 || at==0x1c || at==0x40 || at==0x44 || at==0x4c || at==0x58));
            if (mixedA) return at==mixedA || at==mixedB ? UINT32_MAX : 0u;
            if (fullNeighbor) {
                if (at==fullNeighbor || at==0x40) return UINT32_MAX;
                if (at==4) return otherSpi;
                if (at==0x1c) return 0xf8000000u;
                if (at==0x44) return 0x3fffffffu;
                if (at==0x4c) return 0xfffffffeu;
                assert(at==0x58);
                return 0x00fff000u;
            }
            return at==4 ? otherSpi : UINT32_MAX;
        }
        assert(at==0x3c && pdcVer==0x30000);
        return spiCfg ^ (++spiReads==spiChange ? 0x80000000u : 0u);
    }
    if (w.map==&socMap) {
        assert(at<sizeof smem && !(at&3));
        ++socReads;
        if (socReads==sleepAt) awake=false;
        if (requestDuringAudit) assert(nx_battery_request(1)==-EBUSY);
        return smem[at/4] ^ (at/4==changeWord && socReads>=changeAt ? 1u : 0u);
    }
    if (w.va == reinterpret_cast<uint8_t *>(&pdcVer)) {
        if (at==0x100c) {assert(nxWdogAttached); return irqParam;}
        assert(at == 0x1000 || at == 0x128 || (pdcVer < 0x30200 && at == 0x10));
        const uint32_t word = at == 0x1000 ? pdcVer : at == 0x128 ? pdcCfg : pdcBank;
        return word ^ (++pdcReads == flipAt ? 1u : 0u);
    }
    if (w.va == reinterpret_cast<uint8_t *>(auditRsc)) {
        assert(at < sizeof auditRsc && !(at & 3));
        ++auditReads;
        return auditRsc[at / 4];
    }
    if (&w == &gRsc && at) {
        assert(rsc[0] == 0x30000 && (at == 0xfc8 || at == 0xfcc || at == 0xd04));
        ++tcsReads;
    } else if (w.va == dbBytes) assert((mode == 3 || mode == 2) && !(at & 3) && at < sizeof dbBytes);
    else assert((&w == &gRsc && !at) || (&w == &gAoss && at <= 0x2c && !(at & 3)));
    return *reinterpret_cast<volatile uint32_t *>(w.va + at);
}
#define IOLog(...) do { ++logs; snprintf(logLine, sizeof logLine, __VA_ARGS__); } while (0)
#include "NxWatchdogRoute.inc"

using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static bool online, rejectThread;
static unsigned claims, routers;
static int claimResult;
int kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *) {
    ++threads;
    if (online) return rejectThread ? -1 : KERN_SUCCESS; // no live hardware
    fn(arg, 0);
    return KERN_SUCCESS;
}
void thread_deallocate(thread_t) {}
thread_t current_thread() { return nullptr; }
void thread_set_thread_name(thread_t, const char *) {}
const char *badKey;
unsigned badValue, touchAt;
bool nx_touch_supply_ready() { return touchSeen; }
#include "OnlineArgs.inc"
static const char *builtinArgs = PE_builtin_boot_args;
static const char *poolOverride;
static const char *literalKey,*literalText;
static const char *lookup(const char *args, const char *key) {
    const size_t n = strlen(key);
    while (*args) {
        if (!strncmp(args, key, n) && args[n] == '=') return args + n + 1;
        args += strcspn(args, " \t");
        args += strspn(args, " \t");
    }
    return nullptr;
}
static const char *effectiveArg(const char *key) {
    if (literalKey && !strcmp(key,literalKey)) return literalText;
    if (poolOverride && !strcmp(key, "gpu-pool")) return poolOverride;
    const char *value = lookup(menuArgs, key);
    return value ? value : lookup(builtinArgs, key);
}
static bool PE_parse_boot_arg_str(const char *key, char *buf, size_t bytes) {
    assert(online && bytes >= 3);
    const char *value = !mode && !strcmp(key,"adsp") ? "0" : effectiveArg(key);
    if (!value) return false;
    size_t n = strcspn(value, " \t");
    if (n >= bytes) n = bytes - 1;
    memcpy(buf, value, n);
    buf[n] = 0;
    return true;
}
bool PE_parse_boot_argn(const char *name, unsigned *value, size_t size) {
    assert(size == sizeof mode);
    if (!strcmp(name, "adsp")) *value = mode;
    else if (mode != 2) abort();
    else if (badKey && !strcmp(name, badKey)) {
        if (badValue == UINT32_MAX) return false;
        *value = badValue;
    } else if (online) {
        const char *raw = effectiveArg(name);
        if (!raw) return false;
        *value = unsigned(strtoul(raw, nullptr, 0));
    } else if (!strcmp(name, "battery") || !strcmp(name, "nx-touch") || !strcmp(name, "buttons")) *value = 2;
    else *value = 0;
    return true;
}
#include "NxAdspOnline.h"
extern "C" int nx_wifi_adsp_claim(nx_wcn::Drv2Handoff *handoff) {
    assert(online && nx_battery_request(0) == 2 && nx_battery_request(1) == -EALREADY);
    assert(releases && !allocated && !opens && !tcsReads);
    assert(handoff);
    if (!claimResult) *handoff = {0x30000, 0x80008000, 1, 1, 7};
    ++claims;
    return claimResult;
}

// All of these are forbidden on the observational path.
void *gClientLock;
void *IOLockAlloc() { assert(online && claims && !claimResult); return &claims; }
void sheng_qrtr_start() { assert(online && gClientLock); ++routers; }
void (*sheng_battery_probe)() = [] { assert(online && routers); };
QcomRscLayout gLayout;
QcomRpmhResource gLcx, gLmx;
static bool blocked;
bool nxBlocked() { return blocked; }
static uint32_t nxIpccAcks;
bool nxIpccExplicit() { return awake && !blocked; }
struct NxAopReceipt { uint32_t before, interrupts, post = 0; };
bool nxServiceReceipt(NxAopReceipt &, bool &) { abort(); }
bool nxFinishReceipt(const NxAopReceipt &, bool passed) { return passed; }
bool nxRecheckDrained(uint32_t, uint32_t) { abort(); }
extern "C" int nx_ipcc_claim(int);
extern "C" int nx_pdc_parent(int);
extern "C" int nx_pdc_pin(int);
extern "C" int nx_pdc_spi(int);
void nxWatchdogIrq(void *) { abort(); }
extern "C" int armcpu_nx_pdc_guard(void (*handler)(void *), int (*fn)(void *), void *context) {
    assert(handler==nxWatchdogIrq && fn && context && nxWdogAttached && !spiGuarded);
    // Third guard is the only possible enable store. Inject faults after
    // all outer observations, right as the GIC lock would be acquired.
    const bool enabling=nx_pdc_enable(0)==1;
    if (enabling && ++bankGuards==3) {
        if (bankFault==1) return -103;
        if (bankFault==2) now+=30000000000ull;
        if (bankFault==3) pdcBank=1;
        if (bankFault==4) spiCfg^=0x40;
        if (bankFault==5) ipccConfig^=2;
        if (bankFault==6) otherSpi^=4;
        if (bankFault==7) smem[4096/4+12+9]=kReady;
        if (bankFault==8) pdcCfg=4;
    }
    if (enabling && bankGuards==4 && bankFault==17) return -104;
    if (spiFault==1) return -2;
    if (spiFault>=101 && spiFault<=104) return -int(spiFault);
    if (spiFault==2) pdcBank=0x10000;
    if (spiFault==3) spiCfg^=0x80000000;
    if (spiFault==4) ipccConfig^=2;
    if (spiFault==5) otherSpi^=1;
    if (spiFault==6) pdcCfg=4;
    if (spiMapped && spiFault==15) smem[4096/4+12+9]=kReady;
    if (spiMapped && spiFault==16) now+=30000000000ull;
    spiGuarded=true;
    const int rc=fn(context);
    spiGuarded=false;
    if (enabling && bankGuards==3 && bankFault==9) return -2;
    return spiFault==7 && spiWrites ? -2 : rc;
}
void ipccIrq(void *) { abort(); }
int armcpu_nx_adsp_reserve(uint32_t id, void (*handler)(void *)) {
    if (id==518) {
        assert(handler==nxWatchdogIrq && !nxWdogAttached && !parentRequests);
        assert(nxIpccAttached && reservations==1 && nx_pdc_parent(0)==1);
        assert(nx_pdc_parent(1)==-EBUSY && nx_ipcc_claim(1)==-EBUSY);
        assert(nx_battery_request(0)==2 && nx_battery_request(1)==-EALREADY);
        assert(pdcBank==0 && pdcCfg==4 && spiCfg==UINT32_MAX);
        ++parentRequests;
        if (parentFault==2) return -EBUSY;
        // Model the SPI word independently of GICD_ICFGR. The driver
        // itself can only reserve the masked line.
        if (parentFault==1) spiCfg^=0x40;
        if (parentFault==4) spiCfg^=0x41;
        if (parentFault==5) pdcBank=1;
        if (parentFault==6) pdcCfg=6;
        if (parentFault==7) spiChange=spiReads+4;
        if (parentFault==8) ipccConfig^=1;
        if (parentFault==9) failAt=maps+2;
        return 0;
    }
    assert(id==261 && handler==ipccIrq && !nxIpccAttached && !reservations);
    ++reservations;
    assert(nx_ipcc_claim(0)==1 && nx_ipcc_claim(1)==-EBUSY);
    assert(nx_battery_request(0)==2 && nx_battery_request(1)==-EALREADY);
    return refuseReserve ? -EBUSY : 0;
}
void wr(const Window &w, uint64_t off, uint32_t value) {
    if (w.va==reinterpret_cast<uint8_t *>(&spiCfg)) {
        assert(spiMapped && spiGuarded && ++spiWrites==1 && nx_pdc_spi(0)==1);
        assert(nx_pdc_spi(1)==-EBUSY && nx_battery_request(1)==-EALREADY);
        assert(off==0x3c && value==0xffffffbf && spiCfg==UINT32_MAX);
        assert(!pdcBank && pdcCfg==6 && pinWrites==1 && nx_battery_request(0)==4);
        if (spiFault!=8) spiCfg=value;
        if (spiFault==9) spiCfg^=1;
        if (spiFault==10) awake=false;
        if (spiFault==11) pdcBank|=64;
        if (spiFault==12) pendingOnReserve=true;
        if (spiFault==13) otherSpi^=2;
        if (spiFault==14) smem[4096/4+12+9]=kReady;
        return;
    }
    if (w.va==reinterpret_cast<uint8_t *>(&pdcVer)) {
        if (off==0x10) {
            assert(spiGuarded && bankGuards==3 && bankMaps==1 && ++bankWrites==1);
            assert(!pdcBank && value==0x40 && pdcCfg==6 && spiCfg==0xffffffbf);
            assert(pinWrites==1 && spiWrites==1 && nx_pdc_pin(0)==2 && nx_pdc_spi(0)==2);
            assert(nx_pdc_enable(0)==1 && nx_pdc_enable(1)==-EBUSY);
            assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY);
            if (bankFault!=10) pdcBank=value;
            if (bankFault==11) pdcBank|=0x80000000;
            if (bankFault==12) parentFault=3;
            if (bankFault==13) spiCfg^=1;
            if (bankFault==14) touchSeen=false;
            if (bankFault==15) smem[4096/4+12+9]=kReady;
            if (bankFault==16) ipccConfig^=2;
            return;
        }
        assert(pinMap && ++pinWrites==1 && off==0x128 && value==6 && pdcCfg==4);
        assert(nx_pdc_pin(0)==1 && nx_pdc_pin(1)==-EBUSY);
        assert(awake && touchSeen && !pdcBank && spiCfg==UINT32_MAX && nx_battery_request(0)==4);
        if (pinFault!=1) pdcCfg=value;
        if (pinFault==2) parentFault=3;
        if (pinFault==3) pdcBank=1;
        if (pinFault==4) spiCfg^=64;
        if (pinFault==5) ipccConfig^=1;
        if (pinFault==6) awake=false;
        if (pinFault==7) otherSpi=0x55;
        if (pinFault==8) smem[4096/4+12+9]=kReady;
        return;
    }
    assert(&w==&gIpcc && w.va==reinterpret_cast<uint8_t *>(&ipccConfig));
    assert(nxIpccAttached && !pendingOnReserve && reservations==1 && nx_ipcc_claim(0)==1);
    assert(off==QCOM_IPCC_CONFIG && (ipccConfig&1) && value==(ipccConfig&~1u));
    ++configWrites;
    if (!staleConfig) ipccConfig=value;
}
bool nxDoorbellsAvailable() { return true; }
void nxStop() { abort(); }
struct Image;
QcomSmp2p gP2p;
QcomQmp gQmp;
int gStopEntry;
unsigned inject, copies, resets, wakes, handovers, crashes;
volatile uint32_t *remoteValue;
bool PE_parse_boot_argn(const char *arg, char *, size_t) { assert(!strcmp(arg, "adsp-fw")); return false; }
void note(const char *, const char *) { abort(); }
void kickSmp2p() { assert(inject); }
void kickAop(void *) { abort(); }
bool attachIrqs() {
    assert(inject && !mockAttached);
    mockAttached = true;
    return nxWatchdog.confirm(nx_adsp::Pdc6::decode(0x30200, 14), 0, 518, 0xa007);
}
int sendLoadState() { assert(inject); return 0; }
int vote(uint32_t cx, uint32_t mx) {
    if (!cx && !mx) {
        assert(inject == 13 || inject == 14);
        ++handovers;
        if (inject==14) blocked=true;
        return 0;
    }
    assert(inject && cx == 2 && mx == 3);
    if (inject == 1) *remoteValue = kHandover;
    return 0;
}
int authenticateHeader(Image &, unsigned, uint64_t) { assert(inject); return 0; }
int loadSegments(Image &, uint64_t base, uint64_t) {
    assert(inject && base == (copies ? kAdspBase : kDtbBase));
    if (++copies + 1 == inject) *remoteValue = kReady;
    return 0;
}
bool scm(unsigned command, unsigned, unsigned pas, unsigned, unsigned) {
    assert(inject >= 3 && command == QCOM_SCM_PAS_AUTH_AND_RESET && pas == (resets ? kPasAdsp : kPasDtb));
    if (resets) {
        assert(resets == 1 && nxWatchdog.state() == nx_adsp::Watchdog::Starting);
        if (inject == 4) assert(nxWatchdog.edge());
        if (inject == 5) return false;
    }
    ++resets;
    return true;
}
bool scmOk(bool ok) { return ok; }
void absolutetime_to_nanoseconds(uint64_t in, uint64_t *out) { *out = inject >= 6 ? in*1000000 : in; }
void readCrashReason() { ++crashes; }
void nxBatteryInterrupted() {}
bool startGlink() { abort(); }
struct { unsigned pollMs() const { abort(); } } gNxBattery;
bool pendingClients() { abort(); }
unsigned waitEvents(unsigned);
void service(unsigned);
bool allowAlloc, locked;
bool lockSmem() { assert(allowAlloc && !locked); return locked = true; }
void unlockSmem() { assert(locked); locked = false; }

// adsp=3 opens one image at a time. The active preflight retains two.
uint8_t dtb[512], dsp[512];
unsigned closes, transient, endpoints;
uint64_t now, delayOnRead;
bool noMemory, missingDtb, failHash;
constexpr int kMillisecondScale = 1000000;
uint64_t mach_absolute_time() { return now; }
uint64_t sleptNs;
uint64_t mach_continuous_time() { return now + sleptNs; }
void clock_interval_to_deadline(unsigned ms, int, uint64_t *deadline) { *deadline = now + ms; }
void IOSleep(unsigned ms) {
    assert(mode == 3 || (mode == 2 && ms == 100));
    now += ms;
    assert(now <= 15000);
    if (mode == 2 && now >= touchAt) touchSeen = true;
}
void *IOMallocData(size_t bytes) {
    assert((mode == 3 || mode == 2) && !allocated && bytes == kCmdDbSize);
    if (noMemory) return nullptr;
    ++allocated;
    return malloc(bytes);
}
void IOFreeData(void *buf, size_t bytes) {
    assert(allocated && bytes == kCmdDbSize);
    --allocated;
    free(buf);
}
struct IOBufferMemoryDescriptor { void complete() { abort(); } void release() { abort(); } };
int sheng_fw_open(const char *path, void **out, uint64_t *size) {
    assert((mode == 3 && nx_adsp_preflight[0] == 1 && opens == closes) || (mode == 2 && opens < 2 && !closes));
    if (transient) { --transient; return ENXIO; }
    if (!strcmp(path, "modem:adsp_dtb")) {
        if (missingDtb) return ENOENT;
        *out = dtb;
    } else {
        assert(!strcmp(path, "modem:adsp"));
        *out = dsp;
    }
    ++opens;
    *size = sizeof dsp;
    return 0;
}
int sheng_fw_read(void *handle, uint64_t at, void *to, size_t size) {
    assert((mode == 2 ? opens > closes : opens == closes + 1) && (handle == dtb || handle == dsp));
    assert(at < sizeof dsp && size <= sizeof dsp - at);
    if (size == 1) {
        ++endpoints;
        now += delayOnRead;
        if (failHash && handle == dsp && at == 511) return EIO;
    }
    memcpy(to, static_cast<uint8_t *>(handle) + at, size);
    return 0;
}
void sheng_fw_close(void *) { assert(mode == 2 ? opens > closes : opens == closes + 1); ++closes; }
void nxStagedWorker() { abort(); }
void nxStagedAbort() { nxStagedResult(false); }
// The GLINK worker lives in its own harness. Reproduce only its atomic
// status and watchdog admission here, never a request or transport.
constexpr unsigned NxComplete=3;
static unsigned nxGlinkState;
static bool linkHealthy;
static unsigned nxLinkRead(const unsigned &word) { return word; }
static bool nxLinkLive() {
    return nxStagedBoot() && linkHealthy && !nxBlocked() && nxAuditAwake() && nx_touch_supply_ready();
}
#include "NxSurvey.inc"

// Actual startup loop and SMP2P parser. Only time and the inbound
// doorbells are simulated. An unrelated AOP event is not a DSP IRQ.
unsigned waitEvents(unsigned ms) {
    assert(ms && inject>=6 && ++wakes<=4 && nxWatchdog.state()==nx_adsp::Watchdog::AwaitReady);
    if (inject==6) { assert(nxWatchdog.edge()); return 32; }
    if (inject==7 || inject==13 || inject==14) {
        *remoteValue = kReady | (inject==7 ? 0 : kHandover);
        return kEvSmp2p;
    }
    if (wakes==1 && inject!=9) return kEvSmp2p;
    *remoteValue=kReady;
    if (inject==10) remoteValue[-9]=0; // bad magic after the notice
    if (inject==11) *remoteValue|=kFatal;
    if (inject==12 && wakes==2) { assert(nxWatchdog.edge()); return 32; }
    if (inject==15) {
        remoteValue[-6]=0x20010;
        for (unsigned i=0;i<5;++i) remoteValue[i+1]=remoteValue[int(i)-4];
        remoteValue[-4]=0; // slave-kernel moved from slot 0 to 1
    }
    if (inject==16 && wakes==2) { remoteValue[-9]=0; return kEvSmp2p; }
    if (inject==16) remoteValue[-9]=QCOM_SMP2P_MAGIC;
    if (inject==17 && wakes==2) blocked=true;
    now+=ms;
    return 0;
}
void service(unsigned bits) {
    if (nxBlocked()) { fail(StDoorbells,-16); return; }
    assert(!nxClientEvents(bits));
}

constexpr unsigned toc = (kSmemSize - 4096) / 4;
constexpr unsigned part = 4096 / 4;
void fixture(unsigned bytes = QCOM_SMP2P_ITEM_BYTES, unsigned padding = 0) {
    memset(smem, 0, sizeof smem);
    smem[toc] = 0x434f5424; smem[toc + 1] = 1; smem[toc + 2] = 1;
    smem[toc + 8] = part * 4; smem[toc + 9] = 4096;
    smem[toc + 11] = 2 << 16; smem[toc + 12] = 8;
    smem[part] = 0x54525024; smem[part + 1] = 2 << 16; smem[part + 2] = 4096;
    smem[part + 3] = 32 + 16 + bytes + padding; smem[part + 4] = 4096;
    smem[part + 8] = 0xa5a5 | (443u << 16); smem[part + 9] = bytes; smem[part + 10] = padding << 16;
    // Even truncated items have valid-looking data beyond their declared end.
    uint32_t payload[QCOM_SMP2P_ITEM_BYTES / 4] = {};
    QcomSmp2p state = {};
    qcom_smp2p_init_out(&state, payload, 2, 0);
    const int entry = qcom_smp2p_add_entry(&state, "slave-kernel");
    assert(entry == 0 && qcom_smp2p_update(&state, entry, 6, 6));
    memcpy(reinterpret_cast<uint8_t *>(&smem[part + 12]) + padding, payload, sizeof payload);
    aoss[0] = 0x4d41494c;
    aoss[3] = aoss[9] = 0xffff;
    rsc[0] = 0x30010000;
}

void run(unsigned arg, unsigned failMap = 0) {
    static uint32_t before[kSmemSize / 4];
    memcpy(before, smem, sizeof before);
    memset(native_adsp_stats, 0, sizeof native_adsp_stats);
    mode = arg; failAt = failMap;
    maps = releases = logs = threads = tcsReads = 0;
    opens = closes = endpoints = 0;
    now = 0;
    sheng_adsp_probe();
    assert(!gSmemW.va && !gAoss.va && !gRsc.va && !gMutex.va && !gIpcc.va);
    assert(!gSmem.base && !gPart.size && !gClientLock);
    assert(!memcmp(before, smem, sizeof before));
    assert(!allocated && opens == closes && !gDtbImage.file && !gAdspImage.file);
    if (arg == 3) {
        assert(threads == 1 && logs == 2 && strstr(logLine, "NXADSP preflight ") == logLine);
        assert(maps == releases + (failMap ? 1 : 0));
        sheng_adsp_probe();
        assert(threads == 1 && logs == 2);
        return;
    }
    assert(!opens && !nx_adsp_preflight[0]);
    if (arg != 1) { assert(!threads && !logs && !maps); return; }
    assert(threads == 1 && logs == 1 && strstr(logLine, "NXADSP survey ") == logLine);
    assert(maps == (failMap ? failMap : 3) && releases == maps - (failMap ? 1 : 0));
    assert(tcsReads == ((!failMap && rsc[0] == 0x30000) ? 3u : 0u));
    if (!tcsReads) assert(nx_rsc_sample == -1);
    sheng_adsp_probe();
    assert(threads == 1 && logs == 1);
}

// Use a real pre-existing SMEM entry. qcom_smem_alloc reports Exists even
// for entries smaller than requested. Neither lookup nor reuse may change it.
void inherited(uint16_t id, uint32_t bytes, unsigned padding, bool valid) {
    fixture(bytes, padding);
    smem[toc + 9] = smem[part + 2] = smem[part + 4] = 65536;
    smem[part + 8] = 0xa5a5 | (uint32_t(id) << 16);
    static uint32_t before[kSmemSize / 4];
    memcpy(before, smem, sizeof smem);
    gSmemW.va = reinterpret_cast<uint8_t *>(smem);
    gSmem = {gSmemW.va, sizeof smem};
    assert(!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart));
    uint32_t actual = 0;
    volatile uint8_t *data = item(id, &actual);
    assert((data != nullptr) == valid && actual == (valid ? bytes : 0));
    if (id == kItemOut || id == kItemGlinkDesc || id == kItemGlinkTx) {
        const unsigned request = id == kItemOut ? QCOM_SMP2P_ITEM_BYTES : id == kItemGlinkDesc ? 32 : kGlinkFifo;
        allowAlloc = true;
        data = gSmemW.va;
        actual = UINT32_MAX;
        const int rc = nxOutputItem(id, request, data, &actual);
        allowAlloc = false;
        assert(!locked && rc == (valid ? 0 : QcomSmemCorrupt));
        assert((data != nullptr) == valid && actual == (valid ? bytes : 0));
        if (valid) assert(data == gSmemW.va + (part + 12) * 4 + padding);
    }
    assert(!memcmp(before, smem, sizeof smem));
    gPart = {};
    gSmem = {};
    gSmemW = {};
}

void put16(uint8_t *p, uint16_t n) { p[0] = uint8_t(n); p[1] = uint8_t(n >> 8); }
void put32(uint8_t *p, uint32_t n) { put16(p, uint16_t(n)); put16(p + 2, uint16_t(n >> 16)); }
constexpr unsigned load = 52 + 32, bss = load + 32, hash = bss + 32;
void firmware(uint8_t *data, uint32_t base, bool relocatable) {
    memset(data, 0, sizeof dsp);
    memcpy(data, "\x7f" "ELF\x01\x01", 6);
    put32(data + 28, 52); put16(data + 42, 32); put16(data + 44, 4);
    put32(data + 52 + 16, 52 + 4 * 32);
    put32(data + load, 1); put32(data + load + 4, 192); put32(data + load + 12, base);
    put32(data + load + 16, 128); put32(data + load + 20, 8192);
    if (relocatable) put32(data + load + 24, QCOM_MDT_RELOCATABLE);
    put32(data + bss, 1); put32(data + bss + 12, base + 8192);
    put32(data + bss + 20, relocatable ? 8192 : 4096);
    put32(data + hash + 4, 448); put32(data + hash + 16, 64); put32(data + hash + 24, QCOM_MDT_TYPE_HASH);
}
constexpr unsigned lcx = 144, lmx = lcx + 24, levels = 144 + 128;
void checkFixture() {
    fixture();
    pdcVer = 0x30200;
    pdcCfg = 14;
    mockAttached = false;
    nxWatchdog = {};
    rsc[0] = 0x30000;
    rsc[0xfc8 / 4] = 1; rsc[0xfcc / 4] = 0; rsc[0xd04 / 4] = 0;
    noMemory = missingDtb = failHash = false;
    delayOnRead = transient = 0;
    firmware(dtb, uint32_t(nx_adsp::dtb.base), false);
    firmware(dsp, 0x20000000, true);
    memset(dbBytes, 0, sizeof dbBytes);
    put32(dbBytes, 1); put32(dbBytes + 4, QCOM_CMD_DB_MAGIC);
    put16(dbBytes + 8, 3); put16(dbBytes + 12, 128); put16(dbBytes + 14, 2);
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *entry = dbBytes + lcx + i * 24;
        memcpy(entry, i ? "lmx.lvl" : "lcx.lvl", 7);
        put32(entry + 16, 0x30010 + 0x10 * i);
        put16(entry + 20, 8); put16(entry + 22, uint16_t(i * 8));
        for (unsigned j = 1; j < 3 + i; ++j) put16(dbBytes + levels + i * 8 + j * 2, uint16_t(j * 16));
    }
}
void check(int state, int error, int dtbKib, int dspKib, int cx, int mx, unsigned failMap = 0) {
    static uint8_t before[kCmdDbSize];
    memcpy(before, dbBytes, sizeof before);
    run(3, failMap);
    const int32_t want[] = {state, error, dtbKib, dspKib, cx, mx};
    assert(!memcmp(want, nx_adsp_preflight, sizeof want) && !memcmp(before, dbBytes, sizeof before));
    if (!failMap || failMap == 4) assert(native_adsp_stats[0] == StSurveyed && nx_rsc_sample == 1);
}
void preflight() {
    checkFixture();
    transient = 2;
    check(2, 0, 12, 16, 2, 3);
    assert(now == 750 && opens == 2 && endpoints == 12);
    assert(!strcmp(logLine, "NXADSP preflight st=2 err=0 dtb_kib=12 dsp_kib=16 lcx=2 lmx=3\n"));
    check(2, 0, 12, 16, 2, 3, 1);
    assert(native_adsp_stats[0] == -StMapped && nx_rsc_sample == -1);
    check(-3, EIO, 12, 16, -1, -1, 4);
    noMemory = true;
    check(-3, ENOMEM, 12, 16, -1, -1);
    checkFixture();
    transient = 100;
    check(-1, ENXIO, -1, -1, 2, 3);
    assert(now < 15000 && !opens);
    checkFixture();
    delayOnRead = 15000;
    check(-1, ETIMEDOUT, -1, -1, 2, 3);
    assert(opens == 1 && endpoints == 1);
    checkFixture();
    missingDtb = true;
    check(-1, ENOENT, -1, 16, 2, 3);
    checkFixture();
    failHash = true;
    check(-2, EIO, 12, -1, 2, 3);
    checkFixture();
    dtb[0] = 0;
    check(-1, 1000 - QcomMdtNotElf, -1, 16, 2, 3);
    checkFixture();
    put32(dtb + load + 12, uint32_t(nx_adsp::dtb.base) - 4);
    check(-1, QcomMdtOutside, -1, 16, 2, 3);
    checkFixture();
    put32(dsp + bss + 20, uint32_t(nx_adsp::dsp.size) - 8191);
    check(-2, QcomMdtOutside, 12, -1, 2, 3);
    checkFixture();
    put32(dsp + bss + 12, 0x20000001);
    check(-2, QcomMdtBadHeaders, 12, -1, 2, 3);
    checkFixture();
    put32(dtb + hash + 4, 319);
    check(-1, QcomMdtBadHeaders, -1, 16, 2, 3);
    checkFixture();
    put32(dtb + hash + 16, 65);
    check(-1, QcomMdtOutside, -1, 16, 2, 3);
    checkFixture();
    put32(dtb + hash + 16, 0);
    check(-1, QcomMdtNoHash, -1, 16, 2, 3);
    checkFixture();
    dbBytes[4] = 0;
    check(-4, QcomRpmhNoDb, 12, 16, -1, -1);
    checkFixture();
    dbBytes[lmx] = 0;
    check(-5, QcomRpmhMissing, 12, 16, 2, -1);
    checkFixture();
    put16(dbBytes + levels, 1);
    check(-4, QcomRpmhNoLevel, 12, 16, -1, 3);
    checkFixture();
    put16(dbBytes + levels + 12, 2);
    check(-5, QcomRpmhCorrupt, 12, 16, 2, -1);
    checkFixture();
    put32(dbBytes + lmx + 16, 0x30010);
    check(-4, QcomRpmhCorrupt, 12, 16, -1, -1);
    checkFixture();
    // Neither an unknown alias nor upper address bits may direct an
    // offline or online power request to a different resource.
    put16(dbBytes + 14, 3);
    memcpy(dbBytes + lmx + 24, "xo.lvl", 6);
    put32(dbBytes + lmx + 24 + 16, 0x30020);
    check(-5, QcomRpmhCorrupt, 12, 16, 2, -1);
    checkFixture();
    put32(dbBytes + lcx + 16, 0xb0010);
    check(-4, QcomRpmhCorrupt, 12, 16, -1, 3);
    checkFixture();
    put32(dbBytes + lcx + 16, 0x40010);
    check(-4, QcomRpmhCorrupt, 12, 16, -1, 3);
}

// Retain the two legacy ARC entries and add the five other requirements
// for either active profile. Keep all table and auxiliary regions disjoint.
constexpr unsigned xoEntry=lcx+2*24, links=144+256, linkData=144+384;
void activeDatabase() {
    put16(dbBytes+14,3);
    memcpy(dbBytes+xoEntry,"xo.lvl",6);
    put32(dbBytes+xoEntry+16,0x30030);
    put16(dbBytes+24,5); put16(dbBytes+26,256); put16(dbBytes+28,384); put16(dbBytes+30,4);
    const char *names[]={"LP0","SH0","MC0","ACV"};
    for (unsigned i=0;i<4;++i) {
        auto *item=dbBytes+links+i*24;
        memcpy(item,names[i],3);
        put32(item+16,0x50000+i*4);
        put16(item+20,8); put16(item+22,uint16_t(8*i));
        auto *aux=dbBytes+linkData+i*8;
        if (i!=3) { put32(aux,1000); put16(aux+4,16); }
        aux[6]=uint8_t(i);
    }
}

void activeChecks() {
    for (unsigned fault = 0; fault < 22; ++fault) {
        checkFixture();
        // A previous boot's successful report must never authorize writes.
        check(2, 0, 12, 16, 2, 3);
        activeDatabase();
        mode = 2;
        opens = closes = endpoints = maps = releases = 0;
        gSmemW.va = reinterpret_cast<uint8_t *>(smem);
        gAoss.va = reinterpret_cast<uint8_t *>(aoss);
        gRsc.va = reinterpret_cast<uint8_t *>(rsc);
        gSmem = {gSmemW.va, sizeof smem};
        gLcx = {}; gLmx = {};
        if (fault != 8) smem[part + 12 + 9] = 0; // slave-kernel
        if (fault == 1) put32(dtb + hash + 4, 319);
        if (fault == 2) put32(dsp + bss + 12, 0x20000001);
        if (fault == 3) failHash = true;
        if (fault == 4) put32(dbBytes + lmx + 16, 0x30010);
        if (fault == 5) put16(dbBytes + levels + 12, 2);
        if (fault == 6) put32(dbBytes + lcx + 16, 0x40010);
        if (fault == 7) noMemory = true;
        if (fault >= 9 && fault < 12) irqConflict = nx_adsp::IrqSurvey::ids[fault - 9];
        if (fault == 12) dbBytes[xoEntry]='z';
        if (fault >= 13 && fault < 17) dbBytes[links+(fault-13)*24]='z';
        if (fault == 17) dbBytes[linkData+6]=10;
        if (fault == 18) dbBytes[linkData+3*8+6]=12;
        if (fault == 19) put32(dbBytes+links+16,0x50004);
        if (fault == 20) put32(dbBytes+xoEntry+16,0x30031);
        if (fault == 21) put16(dbBytes+linkData+4,0);
        native_adsp_stats[3] = -1;
        if (fault) {
            // The actual start path must return before any SMEM write,
            // interrupt setup, AOP message, proxy vote or PAS call.
            assert(!start());
        } else {
            assert(!openImage(gDtbImage, "modem:adsp_dtb") && !openImage(gAdspImage, "modem:adsp"));
            assert(nxPrepareStart() && nxCanLoad());
            gSlave = kReady;
            assert(!nxCanLoad() && native_adsp_stats[0] == -StSmp2p);
            gSlave = 0;
        }
        assert(opens == 2 && !closes && gDtbImage.file == dtb && gAdspImage.file == dsp);
        assert(!allocated && releases == maps && maps == (fault == 7 ? 0u : fault ? 1u : 2u));
        if (!fault || (fault >= 8 && fault < 12)) {
            assert(nx_adsp_preflight[0] == 2 && endpoints == 12);
            assert(gLcx.address == 0x30010 && gLmx.address == 0x30020);
            if (fault == 8) assert(native_adsp_stats[0] == -StFirmware && native_adsp_stats[1] == -114);
            if (fault >= 9) {
                assert(native_adsp_stats[0] == -StDoorbells && native_adsp_stats[1] == -16);
                irqConflict = 0;
            }
        } else {
            assert(nx_adsp_preflight[0] < 0 && !gLcx.address && !gLmx.address);
            assert(native_adsp_stats[0] == (fault <= 3 ? -StFirmware : -StRails));
            if (fault >= 12) {
                assert(nx_adsp_preflight[0]==-6 && nx_adsp_preflight[1]==(fault<17?-ENOENT:-EINVAL));
                assert(nx_adsp_preflight[4]==2 && nx_adsp_preflight[5]==3);
            }
        }
        release(gDtbImage); release(gAdspImage);
        assert(closes == opens);
    }
}

void delayedDoorbells() {
    // Simulate READY/HANDOVER arriving while no event callback can run.
    // A stale gSlave==0 must never authorize the following PAS reset.
    for (inject = 1; inject <= 17; ++inject) {
        checkFixture();
        activeDatabase();
        memset(native_adsp_stats, 0, sizeof native_adsp_stats);
        mode = 2;
        gP2p = {};
        gSlave = 0;
        opens = closes = copies = resets = wakes = handovers = crashes = 0;
        blocked = gHandedOver = nxSmp2pPaused = nxClientPending = false;
        now=0;
        native_adsp_stats[3] = -1;
        remoteValue = &smem[part + 12 + 9];
        *remoteValue = 0;
        aoss[1] = 1;
        aoss[5] = aoss[10] = aoss[11] = aoss[12] = 0xffff;
        aoss[13] = 0x100; aoss[14] = 0x40;
        allowAlloc = true;
        const bool ok=inject==7 || inject==8 || inject==13;
        assert(start()==ok);
        allowAlloc = false;
        if (inject>=8) {
            assert(copies==2 && resets==2 && nxWatchdog.allowClients()==ok);
            assert(handovers==unsigned(inject==13 || inject==14));
            if (ok) assert(native_adsp_stats[0]==StReady && now<5000 && !crashes);
            else if (inject==12) assert(native_adsp_stats[0]==-StDoorbells && nxWatchdog.tripped());
            else if (inject==14 || inject==17) assert(native_adsp_stats[0]==-StDoorbells && native_adsp_stats[1]==-16);
            else if (inject==11) assert(native_adsp_stats[0]==-StReady && native_adsp_stats[1]==-5 && crashes);
            else assert(native_adsp_stats[0]==-StReady && native_adsp_stats[1]==-60 && now>=5000 && now<=5001);
            if (inject==9) assert(wakes==1 && !gP2p.negotiated);
            if (inject==16) assert(nxSmp2pPaused && !gSlave);
            release(gDtbImage); release(gAdspImage);
            continue;
        }
        if (inject >= 4) {
            assert(copies == 2 && resets == (inject == 5 ? 1u : 2u));
            assert(nxWatchdog.tripped() == (inject == 4 || inject == 6));
            assert(nxWatchdog.allowClients() == (inject == 7));
            assert(native_adsp_stats[0] == (inject == 7 ? StReady : inject == 6 ? -StDoorbells : -StStarted));
            assert(native_adsp_stats[1] == (inject == 5 ? -3 : inject == 7 ? 0 : -EIO));
            release(gDtbImage); release(gAdspImage);
            continue;
        }
        assert(!gSlave && !gP2p.in && !gP2p.negotiated && copies == inject - 1 && resets == unsigned(inject == 3));
        assert(native_adsp_stats[0] == -StSmp2p && native_adsp_stats[1] == -114);
        assert(uint32_t(native_adsp_stats[3]) == *remoteValue);
        release(gDtbImage); release(gAdspImage);
    }
    inject = 0;
    blocked = nxSmp2pPaused = false;
    gSlave = 0;
    // Absence is distinct from a malformed or truncated inherited item.
    for (unsigned fault = 0; fault < 16; ++fault) {
        checkFixture();
        gP2p = {};
        *remoteValue = 0;
        if (fault == 1) smem[part + 3] = 32; // absent
        assert(nxLoadBaseline(gSmem));
        if (fault == 2) smem[part + 9] -= 4;
        if (fault == 3) smem[part + 12] = 0; // magic
        if (fault == 4) smem[part + 12 + 2] = 0; // wrong peer
        if (fault == 5) smem[part + 12 + 3] = 0; // no slave-kernel
        if (fault == 6) smem[part + 12 + 5] = 0; // wrong name
        if (fault == 7) smem[part + 8] = 0; // corrupt SMEM entry
        if (fault == 8) *remoteValue = UINT32_MAX;
        if (fault == 9) *remoteValue = kFatal;
        if (fault == 10) *remoteValue = kHandover;
        if (fault == 11) smem[part+12+4]^=1; // SSR changed
        if (fault == 12) smem[part+12+1]^=256;
        if (fault == 13) smem[part+3]=32; // present, then disappeared
        if (fault == 14) {
            smem[part+12+3]+=1u<<16;
            memcpy(&smem[part+22],&smem[part+17],20);
            smem[part+26]=kReady;
            NxSilentPeer peer{};
            assert(!peer.observe(gSmem,gPart));
        }
        if (fault == 15) smem[toc+12]=16;
        static uint32_t before[kSmemSize / 4];
        memcpy(before, smem, sizeof smem);
        assert(nxCanLoad() == (fault < 2));
        if (fault >= 2) {
            assert(native_adsp_stats[0] == -StSmp2p);
            assert(native_adsp_stats[1] == (fault < 8 || fault>10 ? int(QcomSmemCorrupt) : -114));
        }
        assert(!gP2p.in && !gP2p.negotiated && !memcmp(before, smem, sizeof smem));
    }
    // A moving Q6 timestamp supersedes slave-kernel==0 even when the
    // average load is zero. A malformed record must fail independently.
    checkFixture();
    *remoteValue=0;
    const unsigned itemAt=part+smem[part+3]/4;
    smem[part+3]+=32;
    smem[itemAt]=0xa5a5|(634u<<16);
    smem[itemAt+1]=16;
    smem[itemAt+4]=0x10100001;
    assert(nxLoadBaseline(gSmem) && nxCanLoad());
    ++smem[itemAt+6];
    assert(!nxCanLoad() && native_adsp_stats[0]==-StSmp2p && native_adsp_stats[1]==-114);
    smem[itemAt+4]=0;
    assert(!nxCanLoad() && native_adsp_stats[1]==QcomSmemCorrupt);
}

void activeProfile() {
    mode = 2;
    assert(nxAdspIsolated());
    const char *keys[] = {"wifi", "nx-dma", "nx-wcn-power", "nx-acm", "nx-rails", "als",
                "audio", "cam", "usb", "cpufreq", "memory-outside", "bluetooth", "sheng-video",
                "nx-rsc-owner", "nx-touch", "buttons", "keyboard", "gpu-pool", "platform-sleep"};
    for (const char *key : keys) {
        badKey = key;
        badValue = 1;
        assert(!nxAdspIsolated());
    }
    badKey = "buttons"; badValue = UINT32_MAX;
    assert(!nxAdspIsolated());
    badKey = "battery"; badValue = 1;
    assert(nxAdspIsolated());
    badValue = 3;
    assert(!nxAdspIsolated());
    badKey = "sheng-video"; badValue = UINT32_MAX;
    run(2);
    assert(native_adsp_stats[0] == -StDoorbells && native_adsp_stats[1] == -22);
    badKey = nullptr;
    touchAt = 16000;
    adspThread(nullptr, 0);
    assert(!maps && now == 15000 && native_adsp_stats[1] == -60);
    now = 0;
    touchAt = 2100;
    assert(nxWaitForTouch() && now == 2100);
}

static void onlineDatabase(bool phone = false) {
    memset(dbBytes, 0, sizeof dbBytes);
    put32(dbBytes + 4, QCOM_CMD_DB_MAGIC);
    put16(dbBytes + 8, 3); put16(dbBytes + 12, 256); put16(dbBytes + 14, 3);
    put16(dbBytes + 24, 5); put16(dbBytes + 26, 3 * 24); put16(dbBytes + 28, 256); put16(dbBytes + 30, 4);
    constexpr const char *names[] = {"xo.lvl", "lcx.lvl", "lmx.lvl", "LP0", "SH0", "MC0", "ACV",
                                     "CE0", "SN3", "SN0", "SH1"};
    // Domain labels and peaks seen on 9def95e. The table offsets,
    // addresses and scale factors here are synthetic.
    constexpr uint8_t domains[] = {10, 1, 0, 12, 6, 3, 3, 1};
    const unsigned base = phone ? 320 : 256;
    put16(dbBytes + 12, base); put16(dbBytes + 28, base); put16(dbBytes + 30, phone ? 8 : 4);
    for (unsigned i = 0; i < (phone ? 11u : 7u); ++i) {
        uint8_t *entry = dbBytes + 144 + 24 * i;
        uint8_t *aux = dbBytes + 144 + base + 8 * i;
        memcpy(entry, names[i], strlen(names[i]));
        put32(entry + 16, (i < 3 ? 0x30000 : 0x50000) + i * 4);
        if (i == 0) continue; // bi_tcxo_div2 needs no voltage level list.
        put16(entry + 20, 8); put16(entry + 22, uint16_t(i * 8));
        if (i < 3) put16(aux + 2, 0x180);
        else if (i == 6 || i == 10) aux[6] = 1; // enable masks, zero unit/width
        else { put32(aux, 1000); put16(aux + 4, 16); }
        if (phone && i>=3) aux[6] = domains[i-3];
    }
}

static unsigned beforeClaimCalls, beforeClaimFault;
static int beforeClaimReader(char *text, unsigned size, bool (*ready)()) {
    assert(nxAuditBusy && nxOnlineState==1 && ready());
    ++beforeClaimCalls;
    char temp[64];
    assert(nx_adsp_before_claim(temp,sizeof temp,beforeClaimReader)==-EBUSY && !*temp);
    assert(nx_ipcc_claim(1)==-EBUSY);
    assert(nx_battery_request(1)==-EBUSY && nxOnlineState==1);
    assert(ready());
    if (beforeClaimFault==1) touchSeen=false;
    if (beforeClaimFault==2) thermalBusy=true;
    if (beforeClaimFault==3) awake=false;
    if (beforeClaimFault==4) nxOnlineState=2;
    assert(ready()==(beforeClaimFault==0 || beforeClaimFault>4));
    if (beforeClaimFault==5) return -EIO;
    if (beforeClaimFault==6) return int(size);
    if (beforeClaimFault==7) { text[1]='x'; return 1; }
    return snprintf(text,size,"cached");
}
static void beforeClaimTests() {
    char text[64];
    const auto run=[&]() {
        memset(text,'x',sizeof text);
        return nx_adsp_before_claim(text,sizeof text,beforeClaimReader);
    };
    assert(!nxAuditBusy && nxOnlineState==1 && !nxIpccTrial && !nxIpccAttached);
    assert(nx_adsp_before_claim(nullptr,0,beforeClaimReader)==-EINVAL);
    assert(nx_adsp_before_claim(text,sizeof text,nullptr)==-EINVAL);
    const unsigned refused[]={0,2,3,4};
    for (unsigned state:refused) {
        nxOnlineState=state;
        assert(run()==-EBUSY && !*text && !nxAuditBusy);
    }
    nxOnlineState=1;
    nxIpccTrial=2; assert(run()==-EBUSY); nxIpccTrial=0;
    nxIpccAttached=true; assert(run()==-EBUSY); nxIpccAttached=false;
    nxWdogAttached=true; assert(run()==-EBUSY); nxWdogAttached=false;
    nxRscAttached=true; assert(run()==-EBUSY); nxRscAttached=false;
    native_adsp_stats[0]=-5; assert(run()==-EBUSY); native_adsp_stats[0]=0;
    blocked=true; assert(run()==-EBUSY); blocked=false;
    thermalBusy=true; assert(run()==-EBUSY); thermalBusy=false;
    assert(!beforeClaimCalls && !nxAuditBusy);
    if (!nx_online::digit("nx-panel",4)) {
        assert(run()==-EBUSY && !beforeClaimCalls && !nxAuditBusy);
        return;
    }
    for (beforeClaimFault=1;beforeClaimFault<=7;++beforeClaimFault) {
        assert(run()==(beforeClaimFault<5?-EBUSY:beforeClaimFault==5?-EIO:-EOVERFLOW));
        assert(!*text && !nxAuditBusy);
        nxOnlineState=1; thermalBusy=false; awake=touchSeen=true;
    }
    beforeClaimFault=0;
    assert(run()==6 && !strcmp(text,"cached") && beforeClaimCalls==8);
    assert(!nxAuditBusy && !nxIpccTrial && !maps && !threads && !claims);
}
static unsigned boardFault,boardVisits;
static int boardReader(char *text,unsigned size,bool (*ready)()) {
    assert(nxAuditBusy && ready() && nxOnlineState==3);
    assert(!nx_adsp_qup_live(true) && nx_adsp_qup_live(false));
    ++boardVisits;
    char other[128];
    assert(nx_adsp_before_claim(other,sizeof other,beforeClaimReader)==-EBUSY && !*other);
    assert(nx_adsp_observe_pads(other,sizeof other,boardReader)==-EBUSY && !*other);
    assert(nx_soc_status(other,sizeof other)==-EBUSY && !*other);
    assert(nx_adsp_status(other,sizeof other)==-EBUSY && !*other);
    switch (boardFault) {
        case 1: nxOnlineState=4; break;
        case 2: nxStagedState=4; break;
        case 3: nxStagedClaim=false; break;
        case 4: nxGlinkState=4; break;
        case 5: linkHealthy=false; break;
        case 6: blocked=true; break;
        case 7: thermalBusy=true; break;
        case 8: awake=false; break;
        case 9: touchSeen=false; break;
        case 10: return -EIO;
        case 11: return int(size);
        case 12: text[1]='!'; return 1;
    }
    assert(ready()==!boardFault);
    return snprintf(text,size,"pads");
}
static void boardTests(unsigned total) {
    char text[192];
    const unsigned initial=maps;
    auto pads=[&]() { return nx_adsp_observe_pads(text,sizeof text,boardReader); };
    auto reset=[]() {
        nxOnlineState=nxStagedState=nxGlinkState=3;
        nxStagedClaim=linkHealthy=awake=touchSeen=true;
        blocked=thermalBusy=false;
        native_adsp_stats[0]=StReady;
    };
    assert(!nxStagedClaim && !nxStagedState && !native_adsp_stats[0]);
    assert(!nx_adsp_qup_live(true) && !nx_adsp_qup_live(false));
    assert(nx_adsp_observe_pads(nullptr,0,boardReader)==-EINVAL);
    assert(nx_adsp_observe_pads(text,sizeof text,nullptr)==-EINVAL);
    reset();
    if (nx_online::digit("nx-panel",4)) {
        assert(nx_adsp_qup_live(true) && nx_adsp_qup_live(false) && !nxAuditBusy);
        assert(pads()==4 && !strcmp(text,"pads") && boardVisits==1);
        for (boardFault=1;boardFault<=12;++boardFault) {
            assert(pads()==(boardFault<10?-EBUSY:boardFault==10?-EIO:-EOVERFLOW));
            assert(!*text && !nxAuditBusy && boardVisits==boardFault+1);
            if (boardFault<10) {
                assert(!nx_adsp_qup_live(true) && !nx_adsp_qup_live(false));
                assert(pads()==-EBUSY && !*text && boardVisits==boardFault+1);
                assert(nx_soc_status(text,sizeof text)==-EBUSY && !*text);
            }
            reset();
        }
        assert(initial==maps);
        for (unsigned i=1;i<=total;++i) {
            socReads=0; sleepAt=i;
            assert(nx_soc_status(text,sizeof text)==-EBUSY && !*text && socReads==i);
            assert(maps==releases && !nxAuditBusy);
            awake=true;
        }
        sleepAt=0;
        assert(nx_soc_status(text,sizeof text)>0 && strstr(text,"hw=11 ver=65536 sub=0 mtp=0"));
    } else {
        assert(!nx_adsp_qup_live(true));
        assert(pads()==-EBUSY && !*text && !boardVisits);
        assert(nx_soc_status(text,sizeof text)==-EBUSY && !*text && initial==maps);
    }
    native_adsp_stats[0]=0;
    nxOnlineState=1;
    nxStagedState=nxGlinkState=0;
    nxStagedClaim=linkHealthy=false;
}
static void socTests() {
    char report[192];
    const unsigned irq=auditCalls, pins=pdcReads, beforeRsc=auditReads;
    assert(!nxAuditBusy && !maps && !releases && nxOnlineState==1);
    assert(nx_soc_status(nullptr,0)==-EINVAL);
    awake=false;
    assert(nx_soc_status(report,sizeof report)==-EBUSY && !*report && !maps);
    awake=true;
    nxOnlineState=2;
    assert(nx_soc_status(report,sizeof report)==-EBUSY && !maps);
    nxOnlineState=1;
    touchSeen=false;
    assert(nx_soc_status(report,sizeof report)==-EBUSY && !maps);
    touchSeen=true;
    static uint32_t backup[kSmemSize/4];
    memcpy(backup,smem,sizeof smem);
    fixture(128);
    smem[toc+11]=smem[part+1]=0xfffefffe;
    smem[part+8]=(137u<<16)|0xa5a5;
    const unsigned payload=part+12;
    smem[payload]=19; smem[payload+1]=519; smem[payload+2]=0x20000;
    smem[payload+13]=8; smem[payload+14]=0x10000; smem[payload+16]=0;
    socMap.length-=4;
    assert(nx_soc_status(report,sizeof report)==-EIO && !socReads && maps==releases);
    socMap.length+=4;
    requestDuringAudit=true;
    assert(nx_soc_status(report,sizeof report)>0 && !strcmp(report,
        "SOC fmt=19 id=519 rev=2.0 hw=8 ver=65536 sub=0 mtp=1 applied=0"));
    requestDuringAudit=false;
    const unsigned total=socReads;
    assert(total>12 && maps==releases && !nxAuditBusy);
    for (unsigned i=1;i<=total;++i) {
        socReads=0; sleepAt=i;
        assert(nx_soc_status(report,sizeof report)==-EBUSY && !*report && socReads==i);
        assert(maps==releases && !nxAuditBusy);
        awake=true;
    }
    sleepAt=0;
    changeWord=payload+1; changeAt=total/2; socReads=0;
    assert(nx_soc_status(report,sizeof report)==-EIO && !*report);
    changeWord=0;
    assert(nx_soc_status(report,3)==-EOVERFLOW);
    smem[payload+13]=11;
    assert(nx_soc_status(report,sizeof report)>0 && strstr(report,"hw=11 ver=65536 sub=0 mtp=0"));
    boardTests(total);
    assert(!nxAuditBusy && maps==releases && irq==auditCalls && pins==pdcReads && beforeRsc==auditReads);
    assert(!claims && !threads && !routers && !allocated && !opens && !tcsReads);
    memcpy(smem,backup,sizeof smem);
    maps=releases=0;
}

static void auditTests() {
    char report[256];
    assert(!claims && !threads && !routers && !native_adsp_stats[0]);
    auditRsc[0] = 0x30000;
    auditRsc[3] = (8u << 12) | (16u << 27);
    auditRsc[0xd00/4] = 1;
    auditRsc[0xd20/4] = 1;
    auditRsc[0x1260/4] = 7;
    auditRsc[0xd28/4] = auditRsc[0xfc8/4] = auditRsc[0x1268/4] = 1;
    uint32_t before[0x2000/4];
    memcpy(before, auditRsc, sizeof before);
    assert(nx_adsp_status(nullptr,0) == -EINVAL);
    touchSeen = false;
    assert(nx_adsp_status(report,sizeof report)==-EBUSY && !auditCalls && !maps);
    touchSeen = true;
    requestDuringAudit = true;
    assert(nx_adsp_status(report,sizeof report)>0);
    requestDuringAudit = false;
    assert(!strcmp(report,"ADSP rsc=60 ipcc=60 wdog=60 conflict=0 unknown=0 pdc6=unchecked "
                   "drv2=-9 issues=5 irq=1/0 wait=1/0/7 commands=16 xo=unknown ipcc_ack=explicit applied=0"));
    assert(maps==2 && releases==2 && auditCalls==6 && auditReads==32 && mailboxReads==2 && !nxAuditBusy);
    assert(!memcmp(auditRsc,before,sizeof before));
    irqFault=261;
    assert(nx_adsp_status(report,sizeof report)==-EBUSY && !*report && maps==2);
    irqFault=0;
    changedAt=auditCalls+6;
    assert(nx_adsp_status(report,sizeof report)==-EBUSY && !*report && maps==4 && releases==4);
    irqConflict=261;
    assert(nx_adsp_status(report,sizeof report)>0 && !strstr(report,"ipcc_ack=") && mailboxReads==4);
    irqConflict=0;
    ipccConfig=1;
    assert(nx_adsp_status(report,sizeof report)>0 && strstr(report," ipcc_ack=read "));
    ipccConfig=UINT32_MAX;
    assert(nx_adsp_status(report,sizeof report)>0 && strstr(report," ipcc_ack=na "));
    ipccConfig=0;
    mailboxChange=mailboxReads+2;
    assert(nx_adsp_status(report,sizeof report)==-EBUSY && !*report && maps==releases);
    irqConflict=518;
    assert(nx_adsp_status(report,sizeof report)>0 && strstr(report,"conflict=4 unknown=0"));
    irqConflict=1037;
    assert(nx_adsp_status(report,sizeof report)>0 && strstr(report,"conflict=0 unknown=1"));
    irqConflict=0;
    auditRsc[0xd04/4]=UINT32_MAX;
    assert(nx_adsp_status(report,sizeof report)==-EIO && !*report && maps==releases);
    auditRsc[0xd04/4]=0;
    assert(nx_adsp_status(report,3)==-EOVERFLOW && !nxAuditBusy);
    assert(!pdcReads);
    const unsigned beforeRsc = auditReads;
    const unsigned blocked[] = {518, 1518};
    for (unsigned conflict : blocked) {
        irqConflict = conflict;
        assert(nx_pdc_status(report, sizeof report) == -EBUSY && !pdcReads);
    }
    irqConflict = 0;
    pdcVer = 0x30200; pdcCfg = 14;
    requestDuringAudit = true;
    assert(nx_pdc_status(report, sizeof report) > 0 && pdcReads == 4);
    requestDuringAudit = false;
    assert(!strcmp(report,"PDC6 version=30200 type_bits=6 enable_bit=1 wdog=60 v30_reset=0 applied=0"));
    pdcVer = 0x30100; pdcBank = 0x80;
    assert(nx_pdc_status(report, sizeof report) > 0 && pdcReads == 10);
    assert(!strcmp(report,"PDC6 version=30100 type_bits=6 enable_bit=0 wdog=60 v30_reset=0 applied=0"));
    pdcVer = 0x30000; pdcCfg = 4;
    assert(!spiReads);
    spiCfg=0x80000002;
    assert(nx_pdc_status(report, sizeof report) > 0 && strstr(report,"spi_level=0 v30_reset=1 applied=0"));
    assert(spiReads==2 && !strstr(report,"80000002"));
    spiCfg|=64;
    assert(nx_pdc_status(report, sizeof report) > 0 && strstr(report,"spi_level=1 v30_reset=1 applied=0"));
    spiChange=spiReads+2;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report && maps==releases);
    spiCfg=UINT32_MAX;
    assert(nx_pdc_status(report,sizeof report)>0 && maps==releases);
    assert(!strcmp(report,"PDC6 version=30000 type_bits=4 enable_bit=0 wdog=60 "
                   "spi_level=na spi_error=ones applied=0"));
    assert(nx_pdc_status(report,8)==-EOVERFLOW && !nxAuditBusy);
    NxPdcSample sample{};
    assert(nxReadPdc6(sample,true,nxAuditAwake)==-EIO && sample.level<0 && !sample.reset);
    for (unsigned offset=4;offset<=6;++offset) {
        flipAt=pdcReads+offset;
        assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    }
    changedAt=auditCalls+6;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    const unsigned beforeSpiMap=spiReads;
    failAt=maps+2;
    assert(nx_pdc_status(report,sizeof report)>0 && maps==releases+1 && spiReads==beforeSpiMap);
    assert(!strcmp(report,"PDC6 version=30000 type_bits=4 enable_bit=0 wdog=60 "
                   "spi_level=na spi_error=map applied=0"));
    --maps;
    failAt=maps+2;
    flipAt=pdcReads+5;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report && maps==releases+1);
    --maps;
    failAt=maps+1;
    assert(nx_pdc_status(report,sizeof report)>0 && maps==releases+1);
    assert(!strcmp(report,"PDC6 error=pdc_map wdog=60 applied=0"));
    --maps;
    failAt=maps+1;
    changedAt=auditCalls+4;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report && maps==releases+1);
    --maps;
    // No diagnostic can admit a worker, even with an otherwise valid pin.
    pdcCfg=6; pdcBank=64;
    failAt=maps+1;
    assert(nxCheckIrqs(0)==-EIO && maps==releases+1);
    --maps;
    failAt=maps+2;
    assert(nxCheckIrqs(0)==-EIO && maps==releases+1);
    --maps; failAt=0;
    assert(nxCheckIrqs(0)==-EIO && maps==releases);
    pdcCfg=4; pdcBank=0x80;
    awake=false;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    awake=true;
    spiCfg=0;
    const unsigned spiBefore = spiReads;
    assert(nxCheckIrqs(0)==-ENOTSUP && spiReads==spiBefore);
    pdcCfg=6; pdcBank=64;
    assert(nxCheckIrqs(0)==0);
    // A different 3.0 stepping cannot silently skip the SPI word
    // required on this board, even if the main window appears ready.
    spiCfg=UINT32_MAX;
    for (unsigned rev=1;rev<=255;++rev) {
        pdcVer=0x30000+rev;
        assert(nxCheckIrqs(0)==-ENOTSUP && spiReads==spiBefore+2 && maps==releases);
    }
    assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"version=300ff") &&
           !strstr(report,"spi_level=") && strstr(report,"v30_reset=0 applied=0"));
    pdcVer=0x30000;
    spiCfg=64;
    assert(nxCheckIrqs(0)==-ENOTSUP);
    spiCfg=0;
    pdcCfg=0x106;
    assert(nxCheckIrqs(0)==-ENOTSUP && spiReads==spiBefore+4);
    pdcBank=0x80;
    pdcCfg = 0x104;
    assert(nx_pdc_status(report, sizeof report) > 0 && strstr(report,"v30_reset=0 applied=0"));
    pdcCfg = 4;
    pdcBank = 0x42;
    assert(nx_pdc_status(report, sizeof report) > 0 && strstr(report,"enable_bit=1"));
    for (unsigned offset = 4; offset <= 6; ++offset) {
        flipAt = pdcReads + offset;
        assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    }
    pdcBank = UINT32_MAX;
    const unsigned beforeBadPin=spiReads;
    assert(nx_pdc_status(report,sizeof report)>0 && !strcmp(report,"PDC6 error=bank_ones wdog=60 applied=0"));
    assert(nxCheckIrqs(0)==-EIO);
    pdcBank = 0;
    pdcCfg = UINT32_MAX;
    assert(nx_pdc_status(report,sizeof report)>0 && !strcmp(report,"PDC6 error=config_ones wdog=60 applied=0"));
    assert(nxCheckIrqs(0)==-EIO);
    pdcCfg = 5;
    assert(nx_pdc_status(report,sizeof report)>0 && !strcmp(report,"PDC6 error=reserved wdog=60 applied=0"));
    assert(nxCheckIrqs(0)==-EIO && spiReads==beforeBadPin);
    pdcVer = 0x30201;
    pdcCfg = 3;
    assert(nx_pdc_status(report,sizeof report)>0 && !strcmp(report,"PDC6 error=reserved wdog=60 applied=0"));
    pdcCfg = 6;
    changedAt = auditCalls + 6;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    pdcVer = UINT32_MAX;
    flipAt = pdcReads + 2;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report && pdcReads==flipAt);
    assert(nx_pdc_status(report,sizeof report)>0 && !strcmp(report,"PDC6 error=version_ones wdog=60 applied=0"));
    assert(nxCheckIrqs(0)==-ENOTSUP);
    pdcVer = 0x20000;
    assert(nx_pdc_status(report,sizeof report)==-ENOTSUP && !*report);
    assert(maps == releases && auditReads == beforeRsc && !nxAuditBusy);
    nxOnlineState=3;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    assert(nx_adsp_status(report,sizeof report)==-EBUSY && !*report);
    nxOnlineState=0;
    mode=0;
    if (lookup(menuArgs,"nx-panel")[0]=='4') assert(nx_adsp_status(report,sizeof report)>0 && !strstr(report,"ipcc_ack="));
    else assert(nx_adsp_status(report,sizeof report)==-ENOTSUP);
    mode=2;
    nxOnlineState=1;
    assert(!claims && !threads && !routers && !allocated && !opens && !tcsReads);
    maps=releases=0;
}

static void interruptedAudit() {
    pdcVer=0x30000; pdcCfg=4; pdcBank=0; spiCfg=0;
    flipAt=changedAt=spiChange=0;
    char report[256];
    for (unsigned pin=0;pin<3;++pin) {
        spiCfg=pin==2 ? UINT32_MAX : 0;
        auto status=pin?nx_pdc_status:nx_adsp_status;
        const unsigned count=6+(pin?8:34);
        for (unsigned fault=0;fault<2;++fault) {
            loseTouch=bool(fault);
            for (unsigned pos=1;pos<=count;++pos) {
                observed=0;
                interruptAfter=pos;
                assert(status(report,sizeof report)==-EBUSY && !report[0] && observed==pos);
                assert(!nxAuditBusy && maps==releases && nxOnlineState==1 && !claims);
                interruptAfter=0;
                awake=touchSeen=true;
            }
        }
        assert(status(report,sizeof report)>0 && !nxAuditBusy && maps==releases);
        awake=false;
        const unsigned before=auditCalls;
        assert(status(report,sizeof report)==-EBUSY && !report[0] && auditCalls==before);
        assert(nx_battery_request(1)==-EAGAIN && nxOnlineState==1 && !claims);
        awake=true;
    }
    spiCfg=0;
    maps=releases=0;
}

static void standaloneMailbox() {
    const auto init=[](uint32_t cfg) {
        // Simulate a fresh boot for every case, including quarantines.
        nxOnlineState=1;
        gIpcc={};
        nxIpccTrial=0;
        nxIpccTrialMode=UINT32_MAX;
        nxIpccAttached=pendingOnReserve=refuseReserve=staleConfig=false;
        parentFault=parentRequests=nxParentTrial=spiChange=0;
        pinMap=nxPinVeto=false;
        pinWrites=nxPinTrial=pinFault=0;
        spiWrites=nxSpiTrial=spiFault=0;
        nxEnableTrial=bankGuards=bankFault=bankMaps=bankWrites=0;
        nxStagedState=0;
        nxStagedClaim=false;
        nxAdaptiveClaim=false;
        spiMapped=spiGuarded=false;
        fullNeighbor=0;
        nxPinPrevious={};
        irqParam=0x602f;
        otherSpi=UINT32_MAX;
        mixedA=mixedB=0;
        nxWdogAttached=false;
        failAt=irqConflict=mailboxChange=mailboxReads=configWrites=reservations=0;
        maps=releases=0;
        ipccConfig=cfg;
        pdcVer=0x30000; pdcCfg=4; pdcBank=0; spiCfg=UINT32_MAX;
    };
    init(0x21);
    unsigned calls=auditCalls, pins=pdcReads, spi=spiReads;
    assert(nx_ipcc_claim(0)==0 && nx_ipcc_claim(2)==-EINVAL);
    nxAuditBusy=1;
    assert(nx_ipcc_claim(1)==-EBUSY);
    nxAuditBusy=0;
    touchSeen=false;
    assert(nx_ipcc_claim(1)==-EBUSY);
    touchSeen=true;
    assert(!maps && !mailboxReads && auditCalls==calls);
    for (unsigned fault=0;fault<11;++fault) {
        init(0x21);
        if (fault==0) ipccConfig=UINT32_MAX;
        if (fault==1) mailboxChange=2;
        if (fault==2) mailboxChange=4;
        if (fault==3) irqConflict=261;
        if (fault==4) failAt=1;
        if (fault==5) failAt=2;
        if (fault==6) refuseReserve=true;
        if (fault==7) pendingOnReserve=true;
        if (fault==8) mailboxChange=8;
        if (fault==9) staleConfig=true;
        if (fault==10) mailboxChange=12;
        assert(nx_ipcc_claim(1)<0 && !nxAuditBusy && !nxIpccPrimed());
        assert(configWrites==unsigned(fault>=9));
        if (fault<6) {
            assert(!gIpcc.va && !nxIpccAttached && !nx_ipcc_claim(0) && nx_battery_request(0)==1);
            assert(maps==releases+unsigned(failAt!=0));
        } else {
            assert(bool(gIpcc.va)==(fault!=6) && nxIpccAttached==(fault!=6));
            assert(maps==releases+unsigned(fault!=6) && nx_ipcc_claim(0)==3 && nx_battery_request(0)==4);
            assert(nx_ipcc_claim(1)==-EBUSY && nx_battery_request(1)==-EALREADY);
        }
    }
    const uint32_t modes[]={0, 0x20, 1, 0x21, 0x80000101};
    for (uint32_t cfg:modes) {
        init(cfg);
        assert(!nx_ipcc_claim(1) && nxIpccPrimed() && nxIpccAttached && gIpcc.va);
        assert(reservations==1 && configWrites==(cfg&1) && ipccConfig==(cfg&~1u));
        assert(nxIpccTrialMode==ipccConfig && nx_battery_request(0)==1 && !nxAuditBusy);
        calls=auditCalls;
        const auto reads=mailboxReads;
        assert(nx_ipcc_claim(0)==2 && nx_ipcc_claim(1)==-EALREADY);
        assert(calls==auditCalls && reads==mailboxReads && maps==2 && releases==1);
    }
    assert(pdcReads==pins && spiReads==spi && !claims && !threads && !routers && !tcsReads);
    char report[256];
    assert(nx_adsp_status(report,sizeof report)>0);
    assert(!strcmp(report,"ADSP rsc=60 ipcc=61 wdog=60 conflict=2 unknown=0 pdc6=unchecked "
                   "drv2=-9 issues=5 irq=1/0 wait=1/0/7 commands=16 xo=unknown "
                   "ipcc_ack=explicit ipcc_held=1 applied=0"));
    ipccConfig|=1;
    assert(nx_adsp_status(report,sizeof report)>0 && strstr(report,"ipcc_ack=read ipcc_held=1 "));
    ipccConfig=UINT32_MAX;
    assert(nx_adsp_status(report,sizeof report)>0 && strstr(report,"ipcc_ack=na ipcc_held=1 "));
    ipccConfig=nxIpccTrialMode;
    assert(nxCheckIrqs(0)==-ENOTSUP && spiReads==spi);
    pdcVer=0x30200; pdcCfg=14;
    assert(!nxCheckIrqs(0));
    pendingOnReserve=true;
    assert(nxCheckIrqs(0)==-EBUSY);
    const auto reads=mailboxReads;
    assert(nx_adsp_status(report,sizeof report)>0 && !strstr(report,"ipcc_") && reads==mailboxReads);
    init(1);
    assert(!nx_pdc_parent(0) && nx_pdc_parent(2)==-EINVAL && nx_pdc_parent(1)==-ENOTSUP);
    assert(!maps && !parentRequests && !reservations);
    for (unsigned fault=0;fault<10;++fault) {
        init(1);
        assert(!nx_ipcc_claim(1));
        parentFault=fault;
        const unsigned before=spiReads;
        const int rc=nx_pdc_parent(1);
        const int cached=fault==0 ? 2 : fault==1 ? 3 : 4;
        assert(rc==(fault==2 ? -EBUSY : fault>2 ? -EIO : 0));
        assert(nx_pdc_parent(0)==cached && parentRequests==1 && nxWdogAttached==(fault!=2));
        assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY);
        assert(nx_pdc_parent(1)==-EBUSY && nx_ipcc_claim(1)==-EBUSY);
        assert(configWrites==1 && !claims && !threads && !routers && !tcsReads && !nxAuditBusy);
        if (fault<=1) assert(spiReads==before+8 && maps==releases+1);
    }
    for (unsigned fault=0;fault<10;++fault) {
        init(0);
        assert(!nx_ipcc_claim(1));
        if (fault==0) pdcCfg=6;
        if (fault==1) pdcBank=64;
        if (fault==2) spiCfg=0;
        if (fault==3) spiCfg=0x40;
        if (fault==4) spiChange=spiReads+4;
        if (fault==5) irqConflict=518;
        if (fault==6) pendingOnReserve=true;
        if (fault==7) ipccConfig^=2;
        if (fault==8) failAt=maps+2;
        if (fault==9) pdcVer=0x30200;
        assert(nx_pdc_parent(1)==-EBUSY && !nx_pdc_parent(0) && !nxAuditBusy);
        assert(nx_battery_request(0)==1 && !parentRequests && !nxWdogAttached && !configWrites);
    }
    assert(!nx_pdc_pin(0) && nx_pdc_pin(1)==-EBUSY && nx_pdc_pin(2)==-EINVAL);
    const auto masked=[&]() {
        init(1);
        fixture();
        smem[part+12+9]=0;
        now=1000000;
        assert(!nx_ipcc_claim(1) && !nx_pdc_parent(1) && nx_pdc_parent(0)==2);
        assert(!nx_pdc_pin(0) && nx_pdc_pin(1)==-ENOTSUP && !pinMap);
    };
    for (unsigned i=0;i<=8;++i) {
        masked();
        pinFault=i;
        assert(nx_pdc_status(report,sizeof report)>0 && !pinMap);
        assert(!strcmp(report,"PDC6 masked=1 type_bits=4 enable_bit=0 wdog=71 spis=47 gpios=96 "
                             "direct=1 spi_ones=7/7 smem=0 change=0 slave=zero veto=0 applied=0"));
        assert(nx_pdc_pin(1)==-EAGAIN && !pinMap);
        now+=500000000;
        assert(nx_pdc_pin(1)==(i?-EIO:0));
        awake=true;
        assert(nx_pdc_pin(0)==(i?3:2) && pinWrites==1 && nx_pdc_pin(1)==-EALREADY);
        assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY && !nxAuditBusy);
        assert(!claims && !threads && !routers && !tcsReads && maps==releases+1);
        if (!i) assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"type_bits=6"));
    }
    // A 3/7 count alone is insufficient. Reject all 15 pairs when
    // the other four words have mapped bits low.
    constexpr unsigned neighbors[]={4,0x1c,0x40,0x44,0x4c,0x58};
    for (auto a : neighbors) for (auto b : neighbors) if (a<b) {
        masked();
        smem[part+3]=32; // No slave-kernel slot or activity counters.
        mixedA=a;
        mixedB=b;
        assert(nx_pdc_status(report,sizeof report)>0);
        assert(!strcmp(report,"PDC6 masked=1 type_bits=4 enable_bit=0 wdog=71 spis=47 gpios=96 "
                             "direct=1 spi_ones=3/7 smem=0 change=0 slave=absent veto=0 applied=0"));
        now+=1000000000;
        assert(!nx_pdc_pin(1) && nx_pdc_pin(0)==2 && pinWrites==1);
        for (unsigned i=0;i<2;++i) {
            now+=i ? 96000000000ull : 1000000000ull;
            assert(nx_pdc_status(report,sizeof report)>0);
            assert(strstr(report,"PDC6 masked=1 type_bits=6 enable_bit=0 wdog=71 spis=47 gpios=96 "
                                 "direct=1 spi_ones=3/7 smem=0 change=0 slave=absent veto=0 "
                                 "spi486=ones layout=0 bank_idle=1 guard=1 missing=")==report);
            assert(strstr(report," block=layout applied=0") && !strstr(report," missing=0 "));
        }
        now+=1000000000;
        assert(nx_pdc_spi(1)==-ENOTSUP && !spiMapped && !spiWrites);
        assert(!pdcBank && spiCfg==UINT32_MAX && !claims && !threads && !routers && !tcsReads);
        assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY);
    }
    // Replay 3b03ab7 cache generations 7, 8, 11 and 14. With missing=0,
    // +0x40 must be all ones, as all 32 bits are mapped. We did not
    // capture which of the other five words was also all ones.
    for (auto at : neighbors) if (at!=0x40) {
        masked();
        smem[part+3]=32;
        fullNeighbor=at;
        otherSpi=0x80000000;
        assert(nx_pdc_status(report,sizeof report)>0);
        assert(!strcmp(report,"PDC6 masked=1 type_bits=4 enable_bit=0 wdog=71 spis=47 gpios=96 "
                             "direct=1 spi_ones=3/7 smem=0 change=0 slave=absent veto=0 applied=0"));
        now+=1000000000;
        assert(!nx_pdc_pin(1) && nx_pdc_pin(0)==2);
        assert(nx_pdc_status(report,sizeof report)>0);
        assert(!strcmp(report,"PDC6 masked=1 type_bits=6 enable_bit=0 wdog=71 spis=47 gpios=96 "
                             "direct=1 spi_ones=3/7 smem=0 change=0 slave=absent veto=0 "
                             "spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none applied=0"));
        now+=1000000000;
        assert(!nx_pdc_spi(1) && nx_pdc_spi(0)==2);
        for (unsigned i=0;i<2;++i) {
            now+=i ? 60000000000ull : 1000000000ull;
            assert(nx_pdc_status(report,sizeof report)>0);
            assert(!strcmp(report,"PDC6 masked=1 type_bits=6 enable_bit=0 wdog=71 spis=47 gpios=96 "
                                 "direct=1 spi_ones=2/7 smem=0 change=0 slave=absent veto=0 "
                                 "spi486=edge layout=1 bank_idle=1 guard=1 missing=0 block=none applied=0"));
        }
        assert(!pdcBank && pinWrites==1 && spiWrites==1 && spiCfg==0xffffffbf);
        assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY);
        assert(!claims && !threads && !routers && !tcsReads && maps==releases+1);
        // Simulated next step for each possible observed layout with
        // the peer absent, distinct from the captured SPI readbacks.
        now+=1000000000;
        assert(!nx_pdc_enable(1) && nx_pdc_enable(0)==2 && pdcBank==64);
        assert(nx_pdc_status(report,sizeof report)>0);
        assert(!strcmp(report,"PDC6 masked=1 type_bits=6 enable_bit=1 wdog=71 spis=47 gpios=96 "
                             "direct=1 spi_ones=2/7 smem=0 change=0 slave=absent veto=0 "
                             "spi486=edge layout=1 bank_idle=0 guard=1 missing=0 block=none applied=0"));
        assert(bankWrites==1 && nx_battery_request(0)==4 && maps==releases+1);
    }
    const auto prepared=[&]() {
        masked();
        fullNeighbor=0x4c;
        otherSpi=0x80000000;
        assert(nx_pdc_spi(2)==-EINVAL && nx_pdc_spi(1)==-ENOTSUP);
        assert(nx_pdc_status(report,sizeof report)>0);
        now+=1000000000;
        assert(!nx_pdc_pin(1) && nx_pdc_pin(0)==2);
        assert(nx_pdc_spi(1)==-ENOTSUP && !spiMapped);
        assert(nx_pdc_status(report,sizeof report)>0);
        assert(strstr(report,"spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none applied=0"));
        assert(nx_pdc_spi(1)==-EAGAIN && !spiMapped);
        now+=1000000000;
    };
    const char *causes[]={"block=group","block=enabled","block=pending","block=active"};
    for (unsigned i=0;i<4;++i) {
        prepared();
        spiFault=101+i;
        assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,causes[i]));
        spiFault=0;
        assert(nx_pdc_spi(1)==-ENOTSUP && !spiMapped && !spiWrites);
    }
    for (unsigned i=0;i<=16;++i) {
        prepared();
        spiFault=i;
        const int rc=nx_pdc_spi(1);
        awake=true;
        const bool refused=(i && i<=6) || i>=15;
        assert(rc==(i==0 ? 0 : refused ? -EBUSY : -EIO));
        assert(nx_pdc_spi(0)==(i==0 ? 2 : refused ? 4 : 3));
        assert(spiWrites==unsigned(!refused) && nx_pdc_spi(1)==-EALREADY);
        assert(!spiGuarded && !claims && !threads && !routers && !tcsReads && !nxAuditBusy);
        assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY);
        assert(maps==releases+1);
        if (!i) {
            assert(nx_pdc_status(report,sizeof report)>0);
            assert(strstr(report,"spi_ones=2/7") && strstr(report,"veto=0 spi486=edge layout=1 bank_idle=1 guard=1"));
            assert(!pdcBank && spiCfg==0xffffffbf && spiWrites==1);
            spiCfg^=0x80000000;
            assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
        }
    }
    for (unsigned i=0;i<10;++i) {
        prepared();
        if (i==0) now+=30000000000ull;
        if (i==1) failAt=maps+2;
        if (i==2) smem[part+12+9]=kReady;
        if (i==3) parentFault=3;
        if (i==4) spiChange=spiReads+4;
        if (i==5) pendingOnReserve=true;
        if (i==6) irqParam=0x612e;
        if (i==7) otherSpi^=1;
        if (i==8) spiFault=1;
        if (i==9) pdcBank=0x200;
        if (i==8) {
            assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"veto=1") && strstr(report,"guard=0"));
            spiFault=0;
        }
        assert(nx_pdc_spi(1)<0 && !spiWrites && !nxAuditBusy);
        assert(nx_pdc_spi(0)==(i==0 || i==8 ? 0 : 4));
        assert(nx_battery_request(0)==4 && !claims && !threads && !routers && !tcsReads);
    }
    const auto canHandoff=[]() {
        NxAuditLease lease;
        assert(lease.acquired);
        return nxEnabledRouteReady();
    };
    const auto beforeEnable=[&]() {
        prepared();
        assert(!nx_pdc_enable(0) && nx_pdc_enable(2)==-EINVAL && nx_pdc_enable(1)==-ENOTSUP);
        assert(!nx_pdc_spi(1) && nx_pdc_spi(0)==2);
        assert(nx_pdc_enable(1)==-ENOTSUP && !bankMaps && !canHandoff());
        assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"spi486=edge layout=1 bank_idle=1 guard=1"));
        assert(nx_pdc_enable(1)==-EAGAIN && !bankMaps && !bankWrites);
        now+=1000000000;
    };
    const auto enabledFixture=[&]() {
        beforeEnable();
        assert(!nx_pdc_enable(1) && nx_pdc_enable(0)==2 && bankGuards==4);
        assert(!canHandoff() && bankMaps==1 && bankWrites==1 && pdcBank==0x40);
        assert(nx_pdc_status(report,sizeof report)>0);
        assert(strstr(report,"masked=1 type_bits=6 enable_bit=1 wdog=71") &&
               strstr(report,"spi486=edge layout=1 bank_idle=0 guard=1 missing=0 block=none"));
        assert(!canHandoff());
        now+=1000000000;
    };
    for (unsigned i=1;i<=17;++i) {
        beforeEnable();
        bankFault=i;
        const bool wrote=i>=9;
        assert(nx_pdc_enable(1)==(wrote ? -EIO : -EBUSY));
        touchSeen=true;
        assert(nx_pdc_enable(0)==(wrote ? 3 : 4) && nx_pdc_enable(1)==-EALREADY);
        assert(bankWrites==unsigned(wrote) && bankMaps==1 && nxPinVeto && !canHandoff());
        assert(!spiGuarded && !nxAuditBusy && !claims && !threads && !routers && !tcsReads);
        assert(nx_battery_request(0)==4 && nx_battery_request(1)==-EALREADY);
        assert(maps==releases+1);
    }
    // Every stage has separate SMEM/SPI/PDC views. Losing a read-only
    // remap after the store cannot grant another attempt.
    for (unsigned i=1;i<=9;++i) {
        beforeEnable();
        failAt=maps+i;
        assert(nx_pdc_enable(1)==(i>6 ? -EIO : -EBUSY));
        assert(nx_pdc_enable(0)==(i>6 ? 3 : 4) && !canHandoff());
        assert(bankWrites==unsigned(i>6) && nx_pdc_enable(1)==-EALREADY);
        assert(maps==releases+2 && !nxAuditBusy);
    }
    for (unsigned i=0;i<11;++i) {
        beforeEnable();
        if (i==0) now+=30000000000ull;
        if (i==1) pdcBank=64;
        if (i==2) pdcBank=1;
        if (i==3) spiCfg=UINT32_MAX;
        if (i==4) ipccConfig^=1;
        if (i==5) parentFault=3;
        if (i==6) pendingOnReserve=true;
        if (i==7) smem[part+12+9]=kReady;
        if (i==8) irqParam^=1;
        if (i==9) spiFault=101;
        if (i==10) otherSpi^=1;
        assert(nx_pdc_enable(1)<0 && !bankWrites && !bankMaps && !canHandoff());
        assert(nx_pdc_enable(0)==(i ? 4 : 0));
    }
    for (unsigned i=0;i<9;++i) {
        enabledFixture();
        assert(!nxEnabledRouteReady() && canHandoff() && nx_pdc_enable(1)==-EALREADY);
        if (i==0) now+=30000000000ull;
        if (i==1) pdcBank=0;
        if (i==2) pdcBank|=1;
        if (i==3) spiCfg^=1;
        if (i==4) parentFault=3;
        if (i==5) pendingOnReserve=true;
        if (i==6) smem[part+12+9]=kReady;
        if (i==7) spiFault=103;
        if (i==8) failAt=maps+2;
        assert(!canHandoff() && bankMaps==1 && bankWrites==1 && !nxAuditBusy);
        assert(nxPinVeto==bool(i) && nx_battery_request(0)==4);
    }
    // Staged ADSP handoff cases.
    for (int mode=1;mode<=2;++mode)
    for (unsigned fault=0;fault<10;++fault) {
        enabledFixture();
        onlineDatabase(true);
        assert(nx_adsp_start(0)==1 && nx_adsp_start(3)==-EINVAL && nx_adsp_start(-1)==-EINVAL);
        assert(!nxAdaptiveClaim);
        assert(nx_battery_request(1)==-EALREADY);
        if (fault==1) now+=30000000000ull;
        if (fault==2) pendingOnReserve=true;
        if (fault==3) pdcBank|=2;
        if (fault==4) spiCfg^=0x100;
        if (fault==5) smem[part+12+9]=kReady;
        if (fault==6) nxRscAttached=true;
        if (fault==7) claimResult=-EBUSY;
        if (fault==8) rejectThread=true;
        if (fault==9) noMemory=true;
        const int rc=nx_adsp_start(mode);
        assert(nxAdaptiveClaim==((!fault || fault>=7) && mode==2));
        assert(!nxAuditBusy && !tcsReads && bankWrites==1 && spiWrites==1);
        if (!fault) {
            assert(!rc && claims==1 && routers==1 && threads==1 && nxStagedBoot());
            assert(nx_adsp_start(0)==2 && nx_battery_request(0)==3);
            assert(nx_adsp_start(3-mode)==-EALREADY && nxAdaptiveClaim==(mode==2));
            nxStagedResult(true);
            assert(nx_adsp_start(0)==3);
            nxStagedResult(false);
            nxStagedResult(true);
            assert(nx_adsp_start(0)==4 && nx_adsp_start(1)==-EALREADY);
            assert(nx_adsp_start(2)==-EALREADY);
        } else {
            assert(rc<0 && nx_battery_request(0)==4);
            assert(claims==unsigned(fault==7 || fault==8) && threads==unsigned(fault==8));
            if (fault>=7) assert(nx_adsp_start(0)==4 && nx_adsp_start(1)==-EALREADY);
        }
        assert(nx_battery_request(1)==-EALREADY);
        gClientLock=nullptr;
        claimResult=0;
        noMemory=rejectThread=nxRscAttached=false;
        claims=threads=routers=0;
        nxRscHandoff={};
        nxIpccInherited=UINT32_MAX;
        native_adsp_stats[0]=native_adsp_stats[1]=0;
    }
    for (unsigned i=0;i<20;++i) {
        masked();
        if (i==0) irqParam=0;
        if (i==1) irqParam=UINT32_MAX;
        if (i==2) irqParam=0x602e;
        if (i==3) irqParam=0x8906;
        if (i==4) smem[part+12+9]=kReady;
        if (i==5) irqParam=0x5f30;
        if (i==6) smem[part+3]=32;
        assert(nx_pdc_status(report,sizeof report)>0);
        now+=1000000000;
        if (i==6) {assert(strstr(report,"slave=absent")); now+=30000000000ull;}
        if (i==7) smem[part+12+9]=kHandover;
        if (i==8) irqParam=0x612e;
        if (i==9) pdcBank=1;
        if (i==10) pendingOnReserve=true;
        if (i==11) pdcCfg=6;
        if (i==12) otherSpi=0;
        if (i==13) ipccConfig^=2;
        if (i==14) parentFault=3;
        if (i==15) failAt=maps+2;
        if (i==16) smem[part+8]=0;
        if (i==17) nxParentLines.routes[2]^=1;
        if (i==18) touchSeen=false;
        if (i==19) smem[toc+2]=0;
        assert(nx_pdc_pin(1)<0 && !pinWrites && !nx_pdc_pin(0) && !nxAuditBusy);
        touchSeen=true;
        assert(nx_battery_request(0)==4 && !claims && !threads && !routers);
    }
    masked();
    const unsigned slot=part+smem[part+3]/4;
    smem[part+3]+=48;
    smem[slot]=0xa5a5|(606u<<16);
    smem[slot+1]=32;
    otherSpi=0x40;
    assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"spi_ones=6/7 smem=1 change=0"));
    ++smem[slot+5];
    now+=1000000000;
    assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"change=1 slave=zero veto=1"));
    now+=1000000000;
    assert(nx_pdc_pin(1)==-ENOTSUP && !pinMap && !pinWrites);
    masked();
    assert(nx_pdc_status(report,sizeof report)>0);
    failAt=maps+3;
    assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
    now+=1000000000;
    assert(nx_pdc_pin(1)==-ENOTSUP && !pinWrites);
    assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"veto=1"));
    // A dropped reservation or failed mapping must not be forgotten
    // when a second request arrives after the line looks quiet again.
    for (unsigned i=0;i<4;++i) {
        masked();
        assert(nx_pdc_status(report,sizeof report)>0);
        now+=1000000000;
        if (i&1) failAt=maps+2;
        else pendingOnReserve=true;
        if (i<2) assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
        else assert(nx_pdc_pin(1)==-EBUSY);
        pendingOnReserve=false;
        failAt=0;
        assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"veto=1"));
        now+=1000000000;
        assert(nx_pdc_pin(1)==-ENOTSUP && !pinWrites && !nx_pdc_pin(0));
    }
    // A torn sample, unexpected type, or a peer restart cannot be
    // forgotten by reading a later, apparently idle snapshot.
    for (unsigned i=0;i<4;++i) {
        masked();
        assert(nx_pdc_status(report,sizeof report)>0);
        if (i==0) {
            spiChange=spiReads+2;
            assert(nx_pdc_status(report,sizeof report)==-EBUSY && !*report);
        } else {
            if (i==1) pdcCfg=6;
            if (i==2) smem[part+12+4]^=1;
            if (i==3) smem[part+12+3]+=1u<<16;
            assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"veto=1"));
            pdcCfg=4;
        }
        assert(nx_pdc_status(report,sizeof report)>0 && strstr(report,"veto=1"));
        now+=1000000000;
        assert(nx_pdc_pin(1)==-ENOTSUP && !pinWrites && !pinMap);
    }
    // Interrupt the final recheck immediately before the only store.
    // Two passes perform 2 * 3 PDC reads, plus the last three.
    for (unsigned pos=7;pos<=9;++pos) {
        masked();
        assert(nx_pdc_status(report,sizeof report)>0);
        now+=1000000000;
        flipAt=pdcReads+pos;
        assert(nx_pdc_pin(1)==-EBUSY && !pinWrites && nxPinVeto);
        flipAt=0;
    }
    fixture();
    now=0;
    init(0);
    spiCfg=0;
}

static void onlineProfile() {
    assert(!nx_battery_request(0) && nx_battery_request(1) == -ENOTSUP);
    assert(nx_battery_request(2) == -EINVAL);
    online = true;
    const char *pool = lookup(builtinArgs, "gpu-pool"), *clock = lookup(builtinArgs, "board-clock");
    assert(!lookup(menuArgs, "gpu-pool") && pool && !strncmp(pool, "0 ", 2));
    assert(clock && !strncmp(clock, "7 ", 2) && !strncmp(effectiveArg("board-clock"), "0 ", 2));
    builtinArgs = "";
    run(2);
    assert(native_adsp_stats[0] == -StDoorbells && !nx_battery_request(0));
    builtinArgs = PE_builtin_boot_args;
    const char *badPools[] = {"1", "2", "", "-", "-1", "-0", "0x", "0x0", "0x1", "00",
                              "0oops", "4294967296", "0x100000000"};
    for (const char *raw : badPools) {
        poolOverride = raw;
        run(2);
        assert(native_adsp_stats[0] == -StDoorbells && !nx_battery_request(0) && !claims);
    }
    poolOverride = nullptr;
    const char *profile[] = {"nx-co","adsp","battery","als","audio","wifi","nx-dma","nx-wcn-power",
        "ethernet","native-ufs-root","native-ufs-coherent","data-persist","nx-touch","buttons","gpu-addon",
        "usb","cam","cpufreq","cpufreq-boost","thermal","thermal-level","board-clock","platform-sleep",
        "dpu-scanout","memory-outside","sheng-video","log","log-audio","nx-panel"};
    for (const char *key : profile) {
        const char *raw=effectiveArg(key);
        assert(raw && *raw>='0' && *raw<='5');
        char alias[24];
        literalKey=key;
        literalText=alias;
        snprintf(alias,sizeof alias,"%cK",*raw);
        assert(!nx_online::allowed());
        snprintf(alias,sizeof alias,"0x10000000%c",*raw);
        assert(!nx_online::allowed());
        literalKey=literalText=nullptr;
    }
    badKey = "nx-batt-ps"; badValue = 0;
    run(2);
    assert(native_adsp_stats[0] == -StDoorbells && !nx_battery_request(0));
    const char *keys[] = {"wifi", "nx-co", "battery", "nx-touch", "log-audio", "ethernet",
                          "native-ufs-coherent", "cpufreq-boost", "nx-dma", "nx-wcn-power",
                          "nx-batt-ps", "nx-acm-preflight", "nx-lfw", "bluetooth", "data-reset"};
    for (const char *key : keys) {
        badKey = key;
        badValue = 99;
        run(2);
        assert(native_adsp_stats[0] == -StDoorbells && nx_battery_request(1) == -ENOTSUP);
    }
    badKey = nullptr;
    run(2);
    assert(nx_battery_request(0) == 1 && !claims && !routers);
    auditTests();
    interruptedAudit();
    beforeClaimTests();
    socTests();
    standaloneMailbox();
    touchSeen = false;
    assert(nx_battery_request(1) == -EAGAIN && !claims && !maps);
    touchSeen = true;
    onlineDatabase();
    noMemory = true;
    assert(nx_battery_request(1) == -ENOMEM && nx_battery_request(0) == 1 && !claims && !maps);
    noMemory = false;
    failAt = 1;
    assert(nx_battery_request(1) == -EIO && nx_battery_request(0) == 1 && !claims && !allocated);
    char report[192];
    requestDuringRead = true;
    assert(nx_battery_db_text(report, sizeof report) > 0 && strstr(report, "xo.lvl=present"));
    requestDuringRead = false;
    assert(maps == 2 && releases == 1 && !claims && !native_adsp_stats[0]);
    // A previous good inventory must never authorize a handoff. Each
    // terminal failure leaves Wi-Fi alone and publishes the new report.
    for (unsigned fault = 0; fault < 13; ++fault) {
        onlineDatabase();
        uint8_t *xo = dbBytes + 144;
        if (fault < 7) xo[24 * fault] = 'z'; // missing individual dependency
        if (fault == 7) put32(xo + 16, 0x30002); // unaligned XO address
        if (fault == 8) put32(xo + 16, 0x30004); // XO aliases LCX
        if (fault == 9) memcpy(xo + 24, xo, 24); // repeated XO, missing LCX
        if (fault == 10) put16(dbBytes + 144 + 256 + 3 * 8 + 4, 0); // LP0 width
        if (fault == 11) dbBytes[144 + 256 + 6 * 8 + 6] = 10; // preview-only ACV VCD
        if (fault == 12) dbBytes[144 + 256 + 3 * 8 + 6] = 10; // preview-only LP0 VCD
        const int error = fault < 7 ? -ENOENT : -EINVAL;
        const unsigned count = maps;
        assert(nx_battery_request(1) == error && nx_battery_request(0) == 4);
        assert(native_adsp_stats[0] == -StRails && native_adsp_stats[1] == error);
        assert(nx_battery_request(1) == -EALREADY && nx_battery_db_text(report, sizeof report) > 0);
        assert(strstr(report, fault < 7 ? "=missing" : (fault == 10 || fault == 12) ? "LP0=invalid" :
                             fault == 11 ? "ACV=invalid" : "xo.lvl=invalid"));
        if (fault == 11 || fault == 12) {
            assert(nx_battery_plan_text(report, sizeof report) > 0);
            assert(strstr(report, fault == 11 ? "bcm=00071111" : "bcm=70001111"));
            assert(strstr(report, fault == 11 ? "ACV=8@10" : "LP0=16383@10"));
        }
        assert(!claims && !threads && !routers && !allocated && !opens && !tcsReads);
        assert(maps == count + 1 && releases == maps - (failAt ? 1 : 0));
        nxOnlineState = 0;
        run(2);
    }
    onlineDatabase(true);
    pdcVer = 0x30000;
    pdcCfg = 4;
    pdcBank = 0;
    // Both high VCDs must pass together, but must not confer ownership.
    // The unarmed watchdog actually seen on the phone still stops here.
    const unsigned beforePins=pdcReads;
    assert(nx_battery_request(1)==-ENOTSUP && nx_battery_request(0)==1);
    assert(!claims && !threads && !routers && pdcReads>beforePins);
    assert(nx_battery_db_text(report, sizeof report)>0 && strstr(report,"LP0=present SH0=present MC0=present ACV=present"));
    char plan[320];
    assert(nx_battery_plan_text(plan,sizeof plan)>0 && strstr(plan,"bcm=00000000"));
    assert(strstr(plan,"LP0=16383@10 SH0=16383@1 MC0=16383@0 ACV=8@12 CE0=16383@6 SN3=16383@3 SN0=16383@3 SH1=1@1"));
    for (unsigned id : nx_adsp::IrqSurvey::ids) {
        irqFault = id;
        assert(nx_battery_request(1)==-EBUSY && !claims && nx_battery_request(0)==1);
        irqFault = 0;
        irqConflict = id;
        assert(nx_battery_request(1)==-EBUSY && !claims && nx_battery_request(0)==1);
        irqConflict = id+1000;
        assert(nx_battery_request(1)==-EBUSY && !claims && nx_battery_request(0)==1);
        irqConflict = 0;
    }
    assert(maps==releases && !nxAuditBusy);
    // Refuse a regressing route or inaccessible PDC before claiming Wi-Fi.
    flipAt = 0;
    pdcVer = 0x30200;
    for (pdcCfg = 0; pdcCfg < 16; ++pdcCfg) {
        if (pdcCfg == 14) continue;
        const int expected = (pdcCfg & 1) && (pdcCfg & 7) != 7 ? -EIO : -ENOTSUP;
        assert(nx_battery_request(1) == expected && !claims && nx_battery_request(0) == 1);
    }
    pdcCfg = 14;
    changedAt = auditCalls + 6;
    assert(nx_battery_request(1) == -EBUSY && !claims && nx_battery_request(0) == 1);
    flipAt = pdcReads + 4;
    assert(nx_battery_request(1) == -EBUSY && !claims && maps == releases);
    // Both blockers from 100eb67 together. The read-clear candidate
    // never grants a PDC bypass or permission to take the WLAN seal.
    ipccConfig=1;
    pdcVer=0x30000;
    pdcCfg=4;
    pdcBank=0;
    spiCfg=UINT32_MAX;
    const unsigned beforeMailbox=mailboxReads;
    assert(nx_battery_request(1)==-ENOTSUP && !claims && nx_battery_request(0)==1);
    assert(mailboxReads==beforeMailbox && nxIpccInherited==UINT32_MAX);
    pdcVer=0x30200;
    pdcCfg=14;
    ipccConfig=UINT32_MAX;
    assert(nx_battery_request(1)==-EIO && !claims && nx_battery_request(0)==1);
    ipccConfig=0;
    mailboxChange=mailboxReads+2;
    assert(nx_battery_request(1)==-EBUSY && !claims && nx_battery_request(0)==1 && maps==releases);
    maps=releases=0;
    ipccConfig=0x21;
    fixture();
    assert(nx_battery_request(1)==-EBUSY && !claims && !threads && !routers);
    smem[part+12+9]=0;
    smem[part+12+5]=0;
    assert(nx_battery_request(1)==-EBUSY && !claims && maps==releases);
    fixture();
    smem[part+12+9]=0;
    maps=releases=0;
    claimResult = -EBUSY;
    assert(nx_battery_request(1) == -EBUSY && claims == 1 && !threads && !routers);
    assert(nxIpccInherited==UINT32_MAX && ipccConfig==0x21);
    assert(nx_battery_request(0) == 1 && releases == 4);
    claimResult = 0;
    assert(!nx_battery_request(1) && nx_battery_request(0) == 3 && releases == 8);
    assert(nxIpccInherited==0x21 && ipccConfig==0x21);
    assert(nxRscHandoff.version == 0x30000 && nxRscHandoff.irqEnable == 1 &&
           nxRscHandoff.wait0 == 1 && nxRscHandoff.wait2 == 7);
    sheng_adsp_probe();
    assert(nx_battery_request(1) == -EALREADY && threads == 1 && claims == 2 && routers == 1);
    // A failed launch following a successful handoff is terminal too.
    nxOnlineState = 0;
    gClientLock = nullptr;
    rejectThread = true;
    run(2);
    assert(nx_battery_request(1) == -ENOMEM && nx_battery_request(0) == 4);
    assert(nx_battery_request(1) == -EALREADY && threads == 1 && claims == 3);
    online = rejectThread = false;
    fixture();
    nxRscHandoff={};
    nxBeforeLoad={};
    gClientLock = nullptr;
    nxOnlineState = 0;
}

int main() {
    // The absolute clock can pause across sleep. A stale pre-suspend
    // PMIC reading must expire even if the worker did not run.
    using Battery=nx_battery::Reading;
    const Battery reading{6,51,1,2,8840000,-188000,235,nxBatteryClock()};
    sleptNs=(Battery::maxAgeMs-1)*1000000;
    assert(reading.fresh(nxBatteryClock(),Battery::maxAgeMs).publishable());
    sleptNs+=1000000;
    assert(!reading.fresh(nxBatteryClock(),Battery::maxAgeMs).publishable() && !mach_absolute_time());
    sleptNs=0;
    fixture();
    activeProfile();
    onlineProfile();
    run(0); run(4); run(UINT32_MAX);
    rsc[0] = 0x30000;
    for (int mask = 0; mask < 8; ++mask) {
        rsc[0xfc8 / 4] = 0x80 | (mask & 1);
        rsc[0xfcc / 4] = (mask & 2) ? 0x8000 : 0;
        rsc[0xd04 / 4] = (mask & 4) ? 0x7 : 0x5;
        run(1);
        assert(nx_rsc_sample == mask);
    }
    const unsigned failedRead[] = {0xfc8 / 4, 0xfcc / 4, 0xd04 / 4};
    for (unsigned at : failedRead) {
        const uint32_t saved = rsc[at];
        rsc[at] = UINT32_MAX;
        run(1);
        assert(tcsReads == 3 && nx_rsc_sample == -1);
        rsc[at] = saved;
    }
    for (unsigned step = 1; step <= 3; ++step) {
        run(1, step);
        assert(native_adsp_stats[0] == -StMapped && native_adsp_stats[3] == -1);
    }
    fixture();
    run(1);
    assert(!strcmp(logLine, "NXADSP survey stage=2 err=0 slave=6 items=101 aoss=1300 rsc=30010000\n"));
    fixture(QCOM_SMP2P_ITEM_BYTES - 1);
    run(1);
    assert(native_adsp_stats[3] == -1 && native_adsp_stats[4] == 0x100);
    fixture(QCOM_SMP2P_ITEM_BYTES, 1);
    run(1);
    assert(native_adsp_stats[3] == -1 && native_adsp_stats[4] == 0x100);
    fixture();
    smem[part + 12] = 0;
    run(1);
    assert(native_adsp_stats[3] == -1);
    smem[toc + 2] = 0;
    run(1);
    assert(native_adsp_stats[0] == -StSurveyed && native_adsp_stats[1] == QcomSmemNoPartition);
    assert(native_adsp_stats[3] == -1 && !native_adsp_stats[4]);
    smem[toc] = 0;
    run(1);
    assert(native_adsp_stats[1] == QcomSmemNoTable);
    inherited(kItemOut, QCOM_SMP2P_ITEM_BYTES, 0, true);
    inherited(kItemOut, QCOM_SMP2P_ITEM_BYTES - 1, 0, false);
    inherited(kItemOut, QCOM_SMP2P_ITEM_BYTES, 2, false);
    inherited(kItemGlinkDesc, 32, 0, true);
    inherited(kItemGlinkDesc, 32, 4, true);
    inherited(kItemGlinkDesc, 32, 2, false);
    inherited(kItemGlinkDesc, 16, 0, false);
    inherited(kItemGlinkDesc, 40, 0, false);
    inherited(kItemGlinkTx, 16384, 0, true);
    inherited(kItemGlinkTx, 32768, 0, true);
    inherited(kItemGlinkTx, 16376, 0, false);
    inherited(kItemGlinkTx, 16385, 0, false);
    inherited(kItemGlinkRx, 4096, 0, true);
    inherited(kItemGlinkRx, 32, 0, true);
    inherited(kItemGlinkRx, 24, 0, false);
    inherited(kItemGlinkRx, 4095, 0, false);
    preflight();
    activeChecks();
    delayedDoorbells();
}
