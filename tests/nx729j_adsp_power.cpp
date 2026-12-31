// SPDX-License-Identifier: BSD-2-Clause-Patent
// Feed the board IRQ, RPMh and load_state code simulated MMIO and deadlines.
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NxAdspLayout.h"
#include "NxAdspAudit.h"
#include "NxPdc3.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmp2p.h"
#include "NxSurveyConstants.inc"

#ifdef NX_IPCC_PAIR
// Exercise both production halves in the same process. The fake
// distributor and the fake IPCC registers stay independent.
namespace GicModel {
#include "nx729j_armcpu_irq.cpp"
}
#undef sheng_system_sleeping
static GicModel::IpccCall *dist;
#endif

constexpr unsigned irqEnable = 0xd00 / 4, irqStatus = 0xd04 / 4, irqClear = 0xd08 / 4;
constexpr unsigned slotWait = 0xfc0 / 4, control = 0xfc4 / 4, status = 0xfc8 / 4, enable = 0xfcc / 4;
constexpr unsigned cmd0 = 0xfe0 / 4, cmd1 = 0xff8 / 4, complete = 1u << 16;
struct Window {} gRsc, gIpcc, gSmemW, gAoss, gMutex;
#if NX729J_ADSP
constexpr unsigned kIOMapInhibitCache = 1, kIOMapReadOnly = 2;
static const Window *pdc, *spiWindow;
static uint32_t levelWord;
bool nx_touch_supply_ready() { return true; }
static unsigned pdcVersion, pdcConfig, pdcMaps, pdcFail, pdcChange;
bool mapWindow(Window &w, uint64_t base, uint64_t size, unsigned flags) {
    if (base==0x174000f0) {
        assert(!spiWindow && pdc && pdcVersion==0x30000 && size==0x64 && flags==3);
        spiWindow=&w;
        return true;
    }
    assert(!pdc && base == 0xb220000 && size == 0x2000 && flags == 3);
    if (++pdcMaps == pdcFail) return false;
    if (pdcMaps == pdcChange) pdcConfig ^= 8;
    pdc = &w;
    return true;
}
#endif
uint32_t rsc[0x2000 / 4], mailbox[0x400 / 4];
constexpr unsigned wcn=0xd20/4, touch=0x1260/4;
unsigned peerFault,peerAt,peerReads,peerChange;
unsigned slotFault,slotAt,slotPasses,writesAtChange;
QcomRscLayout gLayout;
QcomQmp gQmp;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone;
int32_t native_adsp_stats[16];
unsigned writes, clears, enables, ipccError, rscError, attaches, kicks, waits;
unsigned masked, ipccId, ipccClears, shutdowns, pasError, stopped[2], releases, smemReads;
unsigned ipccCfg, cfgReads, cfgFlipAt, recvReads, queued;
static unsigned cfgDriftAt;
static void (*duringConfig)(), (*afterGate)();
unsigned cfgWrites, cfgFailure;
#if NX729J_ADSP
static unsigned installed, unmasked, rearms, delayedReads, delays, triggers;
static unsigned echoedControl, controlReads;
static bool maskFail, rearmFail, gatedPending;
uint32_t nx_rsc_failure[9];
void IODelay(unsigned us) { assert(us == 1); ++delays; }
#endif
QcomSmp2p gP2p;
uint32_t incoming[QCOM_SMP2P_ITEM_BYTES / 4], outgoing[QCOM_SMP2P_ITEM_BYTES / 4];
bool gGlinkStarted;
int nxCompleted, gSmem, gPart, gDtbImage, gAdspImage;
bool ack;
uint64_t now;
enum Result { Success, LostIrq, Busy, Incomplete0, Incomplete1, Delayed, Foreign, ChangedMask,
              LostPending, BadRead, Issued, TriggeredDone, TriggeredOnly, UnknownBit, MissingIssued, Duplicate } result;
unsigned failWrite, badReg;
constexpr uint32_t active = 1u << 16, triggered = active | (1u << 24);
static bool slotWrite(unsigned reg) {
    return reg == slotWait || reg == control || reg == enable ||
           (reg >= cmd0 - 3 && reg < cmd0) || (reg >= cmd1 - 3 && reg < cmd1);
}

uint32_t rd(const Window &w, uint64_t at) {
#if NX729J_ADSP
    if (&w==spiWindow) {assert(at==0x3c); return levelWord;}
    if (&w == pdc) {
        assert(at == 0x1000 || at == 0x128 || (pdcVersion < 0x30200 && at == 0x10));
        return at == 0x1000 ? pdcVersion : at == 0x128 ? pdcConfig : 64;
    }
#endif
    if (&w == &gIpcc) {
        if (at == QCOM_IPCC_CONFIG) {
            if (++cfgReads == cfgFlipAt) ipccCfg ^= 1;
            if (duringConfig && cfgReads == cfgDriftAt) duringConfig();
            return ipccCfg;
        }
        assert(at == QCOM_IPCC_RECV_ID);
        ++recvReads;
        const uint32_t value = ipccId;
        if (ipccCfg & 1) ipccId = QCOM_IPCC_NONE;
        return value;
    }
    assert(&w == &gRsc && !(at & 3) && at < sizeof rsc);
    const unsigned reg = unsigned(at / 4);
#if NX729J_ADSP
    if (reg==control && controlReads) { --controlReads; return echoedControl; }
    if (reg==irqStatus && gatedPending) return rsc[reg]&rsc[irqEnable];
    if (reg==3 || (reg>=wcn && reg<wcn+4) || (reg>=touch && reg<touch+4)) {
        // The DRV config is read once per pass, before any active slot.
        if (reg==3 && slotFault && ++slotPasses==slotAt) {
            rsc[slotFault]^=slotFault==status ? 0x80u : slotFault==control ? active : 1u;
            writesAtChange=writes;
        }
        if (reg==peerFault && ++peerReads==peerAt) rsc[reg]^=peerChange;
        return rsc[reg];
    }
#endif
    assert(!reg || reg == irqEnable || reg == irqStatus || reg == status ||
           reg == cmd0 || reg == cmd1 || slotWrite(reg));
    return rsc[reg];
}
void wr(const Window &w, uint64_t at, uint32_t value) {
    if (&w == &gIpcc) {
#if NX729J_ADSP
        if (at == QCOM_IPCC_CONFIG) {
            assert(installed==7 && !unmasked && !enables && !recvReads && !cfgWrites);
            assert((ipccCfg & 1) && value==(ipccCfg & ~1u));
            ++cfgWrites;
            if (cfgFailure != 1) ipccCfg = value ^ (cfgFailure == 2 ? 2u : 0u);
            return;
        }
#endif
        if (at == QCOM_IPCC_RECV_CLEAR) {
            assert(value == ipccId);
            if (queued) --queued;
            else ipccId = QCOM_IPCC_NONE;
            ++ipccClears;
            return;
        }
        assert(at == QCOM_IPCC_RECV_ENABLE);
        ++enables;
        return;
    }
    assert(&w == &gRsc && !(at & 3) && at < sizeof rsc);
    const unsigned reg = unsigned(at / 4);
    assert(reg == irqEnable || reg == irqClear || slotWrite(reg));
    if (reg == irqEnable) assert(!((rsc[reg] ^ value) & ~2u));
    ++writes;
#if NX729J_ADSP
    if (reg == control && rsc[reg] == triggered) assert(value == active);
    if (reg == control && value == triggered)
        assert(rsc[reg] == active && rsc[slotWait] == 3 && !(rsc[irqStatus] & 2));
    if (reg == control && value == triggered) ++triggers;
    if (reg == control && rsc[reg]!=value) {echoedControl=rsc[reg]; controlReads=delayedReads;}
    if (reg == irqEnable && (rsc[irqStatus]&2)) assert(value&2);
    if (failWrite == writes) return;
#endif
    rsc[reg] = value;
    if (at / 4 == irqClear) {
        assert(value == 2);
#if NX729J_ADSP
        assert((rsc[status] & 1) && (rsc[cmd0] & complete) && (rsc[cmd1] & complete));
        assert(!(unmasked & 1) && (rsc[irqEnable] & 2));
        assert(!rsc[control] && !rsc[enable] && !rsc[slotWait] && (rsc[irqStatus] & 2));
#endif
        ++clears;
        rsc[irqStatus] &= ~value;
    }
    if (at / 4 == control && (value & (1u << 24))) {
        assert(rsc[enable] == 3 && (rsc[irqEnable] & 2));
        rsc[status] = rsc[cmd0] = rsc[cmd1] = 0;
    }
}
void wake(uint32_t events) { gPending |= events; }
void fail(int stage, int rc) { native_adsp_stats[0] = -stage; native_adsp_stats[1] = rc; }
void readCrashReason() { ++smemReads; }
unsigned smpKicks;
void kickSmp2p() { ++smpKicks; }
volatile uint8_t *item(uint16_t, uint32_t *) { abort(); }
void release(int &) { ++releases; }
void unmap(Window &w) {
#if NX729J_ADSP
    if (&w == pdc) pdc = nullptr;
    if (&w == spiWindow) spiWindow = nullptr;
#else
    (void)w;
#endif
}
static char gateLog[192], ipccLog[192], exitLog[192], receiptLog[192], routeLog[192], loadLog[192];
void IOLog(const char *fmt, ...) {
    char *row = strstr(fmt, "NXADSP gate ") ? gateLog : strstr(fmt, "NXADSP ipcc ") ? ipccLog :
                strstr(fmt, "NXADSP receipt ") ? receiptLog : strstr(fmt, "NXADSP route ") ? routeLog :
                strstr(fmt, "NXADSP load ") ? loadLog : exitLog;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(row, sizeof gateLog, fmt, ap);
    va_end(ap);
    assert(n > 0 && n < int(sizeof gateLog));
    if (row==gateLog && afterGate) afterGate();
}
bool scmOk(bool success) { return success; }
bool scm(unsigned command, unsigned args, unsigned pas, unsigned b, unsigned c) {
    assert(command == QCOM_SCM_PAS_SHUTDOWN && args == 1 && !b && !c && shutdowns < 2 && !writes && !kicks);
    stopped[shutdowns++] = pas;
    return pas != pasError;
}
static void (*irqCallback)(void *);
static void (*lateCallback)(void *);
static bool cleanupEdge, maskError, loseMask;
#if !NX729J_ADSP
static unsigned unmasked;
#endif
int maskSpi(uint32_t spi, bool mask) {
    assert(mask && (spi == 32 + kSpiIpcc || spi == 32 + kSpiRsc || spi == 518));
    masked |= spi == 32 + kSpiIpcc ? 1u : spi == 518 ? 4u : 2u;
#if NX729J_ADSP
    if (spi == 32 + kSpiRsc) {
        if (maskFail) return -1;
        unmasked &= ~1u;
    }
    if (spi == 32 + kSpiIpcc) {
        unmasked &= ~2u;
        if (lateCallback) {
            const auto late = lateCallback;
            lateCallback = nullptr;
            late(nullptr);
        }
    }
#endif
    if (spi == 518) {
        if (cleanupEdge) irqCallback(nullptr);
        if (maskError) return -1;
        if (!loseMask) unmasked &= ~4u;
    }
    return 0;
}
auto armcpu_spi_mask = maskSpi;
#if NX729J_ADSP
unsigned blockedIrq, badAttach, badFlags;
static unsigned routeErrorId, routeErrorBits, wdogError;
static unsigned irqReads, changeAt, invalidAt, routeAt;
static void (*onRescan)();
static bool attachEdge;
int armcpu_nx_adsp_irq(uint32_t id, uint32_t *flags, uint64_t *route) {
    if (onRescan) {
        auto event = onRescan;
        onRescan = nullptr;
        event();
    }
    const unsigned bit = id == 37 ? 1u : id == 261 ? 2u : 4u;
    *flags = installed & bit ? ((id == 518 ? 0x71u : 0x61u) | ((unmasked & bit) ? 2u : 0u)) :
             id == blockedIrq ? 0x22u : 0x20u;
    ++irqReads;
    if (irqReads == invalidAt) return -2;
    if ((installed & bit) && id == routeErrorId && irqReads >= changeAt) *flags ^= routeErrorBits;
    *route = irqReads == routeAt ? 1 : 0;
    return 0;
}
static unsigned enableFail;
static void (*callbacks[3])(void *);
static unsigned transfers, transferFault, maskedFlags;
extern uint32_t nxIpccAcks, nxIpccAopAcks, nxIpccEmpty;
extern bool nxVoteInFlight;
int armcpu_nx_ipcc_receipt(void (*cb)(void *), int (*action)(void *, bool), void *ctx, uint32_t (*detail)[5]) {
    assert(cb == callbacks[1] && installed == 7 && unmasked == 7 && waits == 6);
    assert(routeErrorId == 261 && routeErrorBits == 4 && ++transfers == 1);
#ifdef NX_IPCC_PAIR
    if (dist) {
        using GicModel::IpccCall;
        struct Bridge {
            int (*service)(void *, bool);
            void *context;
            static int invoke(void *opaque, bool commit) {
                auto &b=*static_cast<Bridge *>(opaque);
                assert(GicModel::lock.held && !IpccCall::enabled() && !ipccClears);
                const int rc=b.service(b.context,commit);
                if (!commit) {
                    assert(!ipccClears);
                    dist->disturb(4);
                    if (transferFault==12) ipccId=0x30002;
                } else if (!rc) {
                    assert(ipccId==QCOM_IPCC_NONE);
                    if (ipccClears) {
                        assert(ipccClears==1);
                        IpccCall::pending() &= ~0x20u;
                    } else {
                        // No ACK may be modelled on an empty receipt.
                        assert(recvReads==2 && !(IpccCall::pending() & 0x20u));
                    }
                    dist->disturb(2);
                }
                return rc;
            }
        } bridge{action,ctx};
        GicModel::gSpi[1].handler=GicModel::gNxAdspOwners[1].handler=cb;
        const int rc=GicModel::armcpu_nx_ipcc_receipt(cb,Bridge::invoke,&bridge,detail);
        assert(!GicModel::lock.held);
        if (!IpccCall::enabled()) unmasked &= ~2u;
        if (!(IpccCall::pending() & 0x20)) routeErrorBits=0;
        return rc;
    }
#endif
    if (transferFault == 1) return -2;
    unmasked &= ~2u;
    auto &trace = *detail;
    trace[0] = 2; trace[1] = 0; trace[2] = 261; trace[3] = trace[4] = maskedFlags;
    if (transferFault == 11) { trace[1] = 2; trace[3] = trace[4] = 0; return -4; }
    if (transferFault == 2) ipccId = 0x40002;
    if (transferFault == 3) ipccCfg |= 1;
    if (transferFault == 4) mailbox[16] = QCOM_QMP_MESSAGE;
    if (transferFault == 5) ++native_adsp_stats[2];
    if (transferFault == 6) irqCallback(nullptr);
    if (transferFault == 7) ++queued;
    if (transferFault == 16) return action(ctx, true) ? -5 : 0;
    if (action(ctx, false)) { trace[1] = 7; return -5; }
    assert(recvReads == 1 && !ipccClears);
    trace[0] = 3;
    if (transferFault == 12) ipccId = 0x30002;
    if (transferFault == 13) ipccId = QCOM_IPCC_NONE;
    if (transferFault == 14) ipccCfg |= 1;
    if (transferFault == 15) mailbox[16] = QCOM_QMP_MESSAGE;
    if (transferFault == 17) { trace[1] = 3; return -4; }
    if (transferFault == 18) return action(ctx, false) ? -5 : 0;
    if (transferFault == 19) ++native_adsp_stats[2];
    if (transferFault == 20) ipccId = 0; // an AOP notification after a NONE read
    if (transferFault == 21) ++nxIpccEmpty;
    if (transferFault == 22) nxVoteInFlight = true;
    if (action(ctx, true)) { trace[1] = 7; return -5; }
    assert(ipccId == QCOM_IPCC_NONE);
    if (transferFault == 8) return -6;
    unmasked |= 2;
    if (transferFault != 9) routeErrorBits = 0;
    if (transferFault == 10) levelWord ^= 1;
    if (transferFault == 23) onRescan=[] { ++native_adsp_stats[2]; };
    if (transferFault == 24) onRescan=[] { ++nxIpccAcks; ++nxIpccAopAcks; };
    if (transferFault == 25) onRescan=[] { mailbox[16]=QCOM_QMP_MESSAGE; };
    if (transferFault == 26) onRescan=[] { ++nxIpccEmpty; };
    if (transferFault == 27) onRescan=[] { ipccCfg |= 1; };
    if (transferFault == 28) invalidAt=irqReads+5; // second full scan, IPCC
    if (transferFault == 29) routeAt=irqReads+5;
    trace[0] = 5;
    trace[3] = 0x63;
    return 0;
}
int armcpu_nx_rsc_rearm(void (*cb)(void *), uint32_t count) {
    assert(cb && cb==callbacks[0] && count==rearms+1 && count==clears);
    assert((installed&1) && !(unmasked&1) && !(rsc[irqStatus]&2));
    assert(!rsc[enable] && !rsc[slotWait] && !rsc[control] && !gRscDone && !gRscIrqBits);
    if (rearmFail) return -2;
    ++rearms;
    unmasked|=1;
    return 0;
}
static unsigned slot(uint32_t spi) {
    assert(spi == 37 || spi == 261 || spi == 518);
    return spi == 37 ? 0u : spi == 261 ? 1u : 2u;
}
int armcpu_nx_adsp_reserve(uint32_t spi, void (*callback)(void *)) {
    ++attaches;
    const auto i = slot(spi);
    assert(callback && !unmasked && (installed == (i == 1 ? 0u : i == 0 ? 2u : 3u) ||
                                     (i==0 && installed==6 && callbacks[2]==irqCallback)));
    const unsigned err = i == 0 ? rscError : i == 1 ? ipccError : wdogError;
    if (err) return int(err);
    callbacks[i] = callback;
    if (i == 2) irqCallback = callback;
    installed |= 1u << i;
    return 0;
}
int armcpu_nx_adsp_enable(uint32_t spi, void (*callback)(void *), uint32_t *flags) {
    const auto i = slot(spi);
    assert(installed == 7 && unmasked == (i == 2 ? 0u : i == 1 ? 4u : 6u));
    assert(callback == callbacks[i] && flags && !*flags);
    if (enableFail == spi) return -12;
    *flags = spi == badAttach ? badFlags : i == 2 ? 0xa007 : 0xa003;
    unmasked |= 1u << i;
    if (i == 2 && attachEdge) callback(nullptr);
    return 0;
}
#endif
int attach(uint32_t spi, bool edge, void (*callback)(void *), void *, uint32_t *flags, uint64_t *) {
    ++attaches;
    assert((spi == 32 + 229 || spi == 32 + 5) && !edge && callback && !flags);
    return spi == 32 + 229 ? ipccError : rscError;
}
auto armcpu_spi_attach = attach;
constexpr int kIOReturnNotReady = -10, kMillisecondScale = 1000000;
static void (*duringWait)();
static void (*lateDelivery)();
static unsigned settledWaits;
void IOSleep(unsigned ms) {
    if (waits==6 && ms==2) {
        assert(++settledWaits==1);
        if (lateDelivery) lateDelivery();
        return;
    }
    assert(waits < 6 && ms == (1u << waits) && duringWait);
    ++waits;
    duringWait();
}
void clock_interval_to_deadline(unsigned ms, int, uint64_t *out) { *out = now + ms; }
uint64_t mach_absolute_time() { return now; }
void service(uint32_t) {}
uint32_t waitEvents(uint32_t ms);
template<class F> bool waitUntil(uint32_t ms, F done) {
    assert(ms == 1000);
    ++waits;
    if (ack) mailbox[gQmp.box / 4] = 0;
    return done();
}
#if NX729J_ADSP
static unsigned batteryStops;
static unsigned interruptions;
bool nxCanLoad();
void nxBatteryInterrupted() { ++interruptions; }
void nxBatteryStopped() { ++batteryStops; }
#endif
bool nxAuditAwake() { return true; }
#include "NxPower.inc"
#if NX729J_ADSP
bool nxCanLoad() {
    if (!nxWatchdogOK()) return false;
    if (nxBlocked()) {fail(StDoorbells, -EBUSY); return false;}
    return true;
}
#endif

uint32_t waitEvents(uint32_t ms) {
    const uint64_t start = now;
    now += ms;
    if (!(rsc[irqStatus] & 2)) {
        rsc[irqStatus] |= 2;
        if (result != Busy) rsc[status] = 1;
        if (result != Incomplete0) rsc[cmd0] = complete;
        if (result != Incomplete1 && result != Delayed) rsc[cmd1] = complete;
        if (result == Issued) { rsc[cmd0] |= 256; rsc[cmd1] |= 256; }
        if (result == TriggeredDone) rsc[cmd0]=rsc[cmd1]=0x10101;
        if (result == TriggeredOnly) rsc[cmd1]=0x101;
        if (result == UnknownBit) rsc[cmd0]=0x10103;
        if (result == MissingIssued) rsc[cmd0]=0x10001;
        if (result == Foreign) rsc[irqStatus] |= 4;
        if (result == BadRead) rsc[badReg] = UINT32_MAX;
        if (result != LostIrq) rscIrq(nullptr);
        if (result == Duplicate) rscIrq(nullptr);
        if (result == ChangedMask) rsc[irqEnable] ^= 4;
        if (result == LostPending) rsc[irqStatus] &= ~2u;
    } else if (result == Delayed && start >= 20) rsc[cmd1] = complete;
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}
void reset() {
    memset(rsc, 0, sizeof rsc);
    memset(mailbox, 0, sizeof mailbox);
    memset(native_adsp_stats, 0, sizeof native_adsp_stats);
    writes = clears = enables = ipccError = rscError = attaches = kicks = waits = 0;
    now = gPending = gRscDone = gRscIrqBits = 0;
    masked = ipccClears = shutdowns = pasError = releases = smemReads = 0;
    lateCallback = nullptr;
    duringWait = nullptr;
    lateDelivery=nullptr;
    settledWaits=0;
    loadLog[0]=0;
    gateLog[0] = ipccLog[0] = exitLog[0] = receiptLog[0] = routeLog[0] = 0;
    ipccId = QCOM_IPCC_NONE;
    ipccCfg = cfgReads = cfgFlipAt = recvReads = queued = 0;
    cfgDriftAt=0;
    duringConfig=afterGate=nullptr;
    cfgWrites = cfgFailure = 0;
    nxCompleted = 0;
    failWrite = badReg = 0;
    gLcx.address = 0x30010;
    gLmx.address = 0x30014;
    gLcx.level_count = 6;
    gLmx.level_count = 7;
    gIrq = ack = gHandedOver = gGlinkStarted = false;
    smpKicks = gSlave = 0;
    result = Success;
    armcpu_spi_attach = attach;
    rsc[0] = 0x30000;
    rsc[irqEnable] = 4;
    rsc[irqStatus] = rsc[status] = 1;
    gLayout = qcom_rsc_layout(rsc[0]);
#if NX729J_ADSP
    memset(nx_rsc_failure,0,sizeof nx_rsc_failure);
    rearms=delayedReads=delays=triggers=echoedControl=controlReads=0;
    maskFail=rearmFail=gatedPending=false;
    nxSmp2pPaused = nxClientPending = false;
    nxRscHandoff = {};
    nxIpccOwned = nxIpccExpected = 0;
    nxIpccTrial = 0;
    nxStagedState=0;
    nxStagedClaim=false;
    nxAdaptiveClaim=false;
    assert(!spiWindow);
    levelWord=0xffffffbf;
    nxIpccTrialMode = UINT32_MAX;
    nxIpccInherited = UINT32_MAX;
    nxRscIrqPair=peerFault=peerAt=peerReads=peerChange=0;
    slotFault=slotAt=slotPasses=writesAtChange=0;
    rsc[3]=(8u<<12)|(16u<<27);
    rsc[wcn]=1; rsc[touch]=7;
    rsc[wcn+2]=rsc[touch+2]=1;
    assert(!pdc);
    nxWdogAttached = attachEdge = cleanupEdge = maskError = false;
    loseMask = false;
    unmasked = enableFail = 0;
    nxWatchdog = {};
    installed = routeErrorId = routeErrorBits = wdogError = 0;
    irqReads = changeAt = invalidAt = routeAt = 0;
    nxIpccPhase = nxIpccAcks = 0;
    nxIpccAopAcks = nxIpccEmpty = transfers = transferFault = 0;
    nxLoadAopBase = UINT32_MAX;
    nxReceiptPublished=0;
    onRescan = nullptr;
    maskedFlags = 0x65;
    nxIpccFault = 0;
    pdcMaps = pdcFail = pdcChange = 0;
    pdcVersion = 0x30200;
    pdcConfig = 14;
    irqCallback = nullptr;
    interruptions = 0;
    nxVoteInFlight = nxRscAttached = nxIpccAttached = false;
    nxBlockedSpi = 0;
    armcpu_spi_mask = maskSpi;
#else
    gTcs = -1;
#endif
    qcom_qmp_init(&gQmp, mailbox, sizeof mailbox, [](void *) { ++kicks; }, nullptr);
    gQmp.box = 0x40;
    gQmp.state = QcomQmpOpen;
    gQmp.box_size = 0x100;
    mailbox[0] = 0x4d41494c;
    mailbox[1] = 1;
    for (unsigned i=3; i<=6; ++i) mailbox[i] = mailbox[i+6] = 0xffff;
    mailbox[13] = gQmp.box_size;
    mailbox[14] = gQmp.box;
}
#if NX729J_ADSP
void ipccModes() {
    const uint32_t event = qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);
    for (unsigned fault = 0; fault < 3; ++fault) {
        reset();
        ipccCfg = fault == 0 ? 1u : fault == 1 ? UINT32_MAX : 0u;
        if (fault == 2) cfgFlipAt = 2;
        assert(!attachIrqs() && !attaches && !enables && !gIrq && !recvReads && !ipccClears);
        assert(native_adsp_stats[0] == -StDoorbells);
    }
    for (unsigned fault = 0; fault < 4; ++fault) {
        reset();
        ipccCfg = 0x20;
        assert(attachIrqs() && enables == 3);
        ipccId = event;
        if (fault == 0) ipccCfg |= 1;
        if (fault == 1) ipccCfg = UINT32_MAX;
        if (fault >= 2) cfgFlipAt = cfgReads + fault;
        ipccIrq(nullptr);
        assert(nxBlocked() && masked == 1 && !ipccClears && ipccId == event);
        assert(recvReads == (fault == 3 ? 1u : 0u) && !(gPending & kEvSmp2p));
        assert((nxIpccFault >> 32) == (fault == 3 ? IpccAfter : IpccBefore));
        assert(uint32_t(nxIpccFault) == (fault == 3 ? event : QCOM_IPCC_NONE));
    }
    reset();
    ipccCfg = 0x20;
    assert(attachIrqs());
    ipccId = event;
    queued = 32;
    ipccIrq(nullptr);
    assert(recvReads == 32 && ipccClears == 32 && ipccId == event && !masked);
    ipccIrq(nullptr);
    assert(recvReads == 34 && ipccClears == 33 && ipccId == QCOM_IPCC_NONE && !masked);
}
void onlineMailbox() {
    auto prepare=[](unsigned cfg) {
        reset();
        nxIpccInherited=ipccCfg=cfg;
        rsc[irqEnable]=1;
        rsc[irqStatus]=0;
        nxRscHandoff={rsc[0],rsc[3],1,1,7};
    };
    const uint32_t event=qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS,QCOM_IPCC_SIGNAL_SMP2P);
    const unsigned modes[]={0,1,0x21,0x20,0x80000101};
    // Only RSC must be registered when the staged worker inherits the
    // two masked handlers. Neither stale mailbox data nor an edge on a
    // sibling bit may pass the handoff.
    for (unsigned fault=0;fault<8;++fault) {
        prepare(0x20);
        installed=6;
        callbacks[1]=ipccIrq;
        callbacks[2]=irqCallback=nxWatchdogIrq;
        nxIpccAttached=nxWdogAttached=nxStagedClaim=true;
        nxIpccTrialMode=0x20;
        nxIpccTrial=2;
        pdcVersion=0x30000;
        pdcConfig=6;
        if (fault==1) nxWdogAttached=false;
        if (fault==2) {routeErrorId=518; routeErrorBits=4;}
        if (fault==3) levelWord^=1;
        if (fault==4) ipccId=event;
        if (fault==5) nxRscAttached=true;
        if (fault==6) nxIpccTrial=0;
        if (fault==7) nxRscHandoff={};
        assert(attachIrqs()==!fault && !cfgWrites && !ipccClears);
        if (fault) assert(!unmasked && !enables && !nxIpccOwned);
        else assert(attaches==1 && enables==3 && unmasked==7 && nxIpccOwned && recvReads==1);
    }
    for (unsigned fault=0;fault<6;++fault) {
        prepare(0x20);
        installed=2;
        callbacks[1]=ipccIrq;
        nxIpccAttached=true;
        nxIpccTrialMode=0x20;
        nxIpccTrial=2;
        if (fault==1) ipccCfg=0x21;
        if (fault==2) nxIpccAttached=false;
        if (fault==3) {routeErrorId=261; routeErrorBits=4;}
        if (fault==4) nxRscHandoff={};
        if (fault==5) ipccId=event;
        assert(attachIrqs()==!fault && !cfgWrites && !ipccClears);
        if (!fault) assert(attaches==2 && unmasked==7 && nxIpccOwned && recvReads==1);
        else assert(!unmasked && !nxIpccOwned && !enables && recvReads==unsigned(fault==5));
    }
    for (auto cfg:modes) {
        prepare(cfg);
        assert(attachIrqs() && cfgWrites==(cfg&1) && recvReads==1 && !ipccClears && enables==3);
        assert(ipccCfg==(cfg&~1u) && nxIpccExpected==ipccCfg && nxIpccOwned);
        ipccId=event;
        ipccIrq(nullptr);
        assert(!masked && ipccClears==1 && (gPending&kEvSmp2p));
        const auto reads=recvReads;
        nxStop();
        ipccId=event;
        ipccIrq(nullptr);
        assert(!nxIpccOwned && recvReads==reads && ipccId==event && cfgWrites==(cfg&1));
    }
    for (unsigned fault=0;fault<10;++fault) {
        prepare(0x21);
        if (fault==0) ipccCfg=0x23;
        if (fault==1) ipccCfg=0x20;
        if (fault==2) ipccCfg=UINT32_MAX;
        if (fault==3) wdogError=34;
        if (fault==4) {pdcVersion=0x30000; pdcConfig=4;}
        if (fault==5) {routeErrorId=261; routeErrorBits=4;}
        if (fault==6 || fault==7) cfgFailure=fault-5;
        if (fault==8) ipccId=event;
        if (fault==9) ipccId=0x40002;
        const unsigned prior=ipccId;
        assert(!attachIrqs() && !gIrq && !enables && !ipccClears && !unmasked && !nxIpccOwned);
        assert(cfgWrites==unsigned(fault>=6) && recvReads==unsigned(fault>=8) && ipccId==prior);
    }
    prepare(0x21);
    assert(attachIrqs());
    ipccCfg^=2;
    ipccId=event;
    ipccIrq(nullptr);
    assert(masked==1 && nxBlocked() && recvReads==1 && !ipccClears && ipccId==event);
}
void finalIrqs() {
    const auto prepare = [] {
        reset();
        pdcVersion = 0x30000;
        pdcConfig = 6;
        assert(attachIrqs());
        nxStagedClaim = true;
        nxCompleted = native_adsp_stats[0] = StLoaded;
        irqReads = 0;
        routeErrorId = 261;
        routeErrorBits = 4;
    };
    for (unsigned firstRead = 2; firstRead <= 5; firstRead += 3) {
        // Either scan can meet the ISR. The worker must never touch
        // RECV_ID or clear it itself. One ordinary AOP dispatch suffices.
        for (unsigned bits = 4; bits <= 12; bits += 4) {
            prepare();
            changeAt = firstRead;
            routeErrorBits = bits;
            ipccId = qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);
            duringWait = [] {
                assert(waits == 1 && !recvReads && !ipccClears && !masked);
                ipccIrq(nullptr);
                routeErrorBits = 0;
            };
            const unsigned maps = pdcMaps;
            assert(nxFinalIrqs() && waits == 1 && !writes && !masked);
            assert(ipccClears == 1 && recvReads == 2 && nxIpccAcks == 1 && gPending == kEvAop);
            assert(pdcMaps == maps + (firstRead == 2 ? 1 : 2) && irqReads == firstRead + 7);
            assert(strstr(gateLog, firstRead == 2 ? "rc=0 first=2 " : "rc=0 first=5 "));
            assert(strstr(gateLog, "waits=1 last=0 id=0 flags=63/63/73 ack=0/1"));
        }
    }
    prepare();
    duringWait = [] {};
    assert(!nxFinalIrqs() && waits == 6 && !writes && !recvReads && !ipccClears);
    assert(strstr(gateLog, "waits=6 last=2 id=0 flags=63/67/73"));
    prepare();
    duringWait = [] { routeErrorBits = 0; };
    assert(!nxFinalIrqs() && waits == 1 && strstr(gateLog, "last=12 "));
    prepare();
    duringWait = [] {
        if (waits == 1) { ipccId = 0; ipccIrq(nullptr); }
        else routeErrorBits = 0;
    };
    assert(!nxFinalIrqs() && waits == 2 && nxIpccAcks == 1 && strstr(gateLog, "last=12 "));
    // If only Active remains after the ISR already acknowledged the ID,
    // no second ACK will arrive.
    prepare();
    ipccId = 0;
    ipccIrq(nullptr);
    routeErrorBits = 8;
    duringWait = [] { routeErrorBits = 0; };
    assert(nxFinalIrqs() && waits == 1 && ipccClears == 1);
    prepare();
    duringWait = [] { ipccId = 0x40002; ipccIrq(nullptr); };
    assert(!nxFinalIrqs() && waits == 1 && nxBlocked() && !ipccClears && ipccId == 0x40002);
    assert(strstr(gateLog, "first=2 ") && strstr(gateLog, "last=13 "));
    assert(nxIpccFault == (uint64_t(IpccUnknown) << 32 | 0x40002));
    prepare();
    duringWait = [] { nxWatchdogIrq(nullptr); };
    assert(!nxFinalIrqs() && waits == 1 && nxWatchdog.tripped());
    prepare();
    duringWait = [] { routeErrorBits = 0; ipccCfg = 1; };
    assert(!nxFinalIrqs() && waits == 1 && !recvReads && strstr(gateLog, "last=11 "));
    for (unsigned n=1; n<=6; ++n) {
        prepare();
        invalidAt = n;
        routeErrorBits = 0;
        assert(!nxFinalIrqs() && !waits && !recvReads);
        assert(strstr(gateLog, n < 4 ? "first=1 " : "first=4 "));
        assert(strstr(gateLog, n%3 == 1 ? "id=37 " : n%3 == 2 ? "id=261 " : "id=518 "));
    }
    for (unsigned n=0; n<8; ++n) {
        prepare();
        if (n == 0) routeErrorId = 37;
        if (n == 1) routeErrorId = 518;
        if (n == 2) routeErrorBits |= 2;
        if (n == 3) routeErrorBits |= 64;
        if (n == 4) { changeAt = 5; routeAt = 5; }
        if (n == 5) { changeAt = 5; levelWord ^= 1; }
        if (n == 6) { changeAt = 5; pdcFail = pdcMaps + 1; }
        if (n == 7) nxStagedClaim = false;
        assert(!nxFinalIrqs() && !waits && !writes && !recvReads && !ipccClears);
    }
    // Same exit suffix as 7ecc54f, two very different causes. Revoke
    // ownership before a late IRQ and verify no read or clear is issued.
    prepare();
    ack = true;
    lateCallback = ipccIrq;
    ipccId = 0;
    fail(StDoorbells, -16);
    nxStop();
    assert(strstr(exitLog, "last=9 cleanup=0 spi=261 watchdog=6 mask=0"));
    assert(strstr(ipccLog, "pre=0 phase=3 fault=1 id=ffffffff"));
    assert(!recvReads && !ipccClears && !unmasked && clears == 1 && kicks == 1);
    prepare();
    ipccId = 0x40002;
    ipccIrq(nullptr);
    const auto fault = nxIpccFault;
    lateCallback = ipccIrq;
    fail(StDoorbells, -16);
    nxStop();
    assert(strstr(exitLog, "last=9 cleanup=-7 spi=261 watchdog=6 mask=0"));
    assert(strstr(ipccLog, "pre=261 phase=0 fault=3 id=40002") && nxIpccFault == fault);
    assert(recvReads == 1 && !ipccClears && !writes && !kicks);
    reset();
    nxBlockSpi(kSpiRsc);
    ipccIrq(nullptr);
    assert(nxBlockedSpi == 37 && masked == 3 && !recvReads && !ipccClears);
}
void pendingAop() {
    char snapshot[192];
    reset();
    assert(nxLoadSummary(snapshot,sizeof snapshot)>0 && !strcmp(snapshot,"load v=2 mode=0 receipt=none"));
    assert(nxLoadSummary(nullptr,0)==-EINVAL && !recvReads && !cfgReads);
    nxReceiptPublished=1;
    assert(nxLoadSummary(snapshot,sizeof snapshot)==-EBUSY && !snapshot[0]);
    const auto prepare = [](bool load = false) {
        reset();
        pdcVersion = 0x30000;
        pdcConfig = 6;
        rsc[irqEnable] = 1;
        rsc[irqStatus] = 0;
        nxRscHandoff = {rsc[0],rsc[3],1,1,7};
        nxIpccInherited = ipccCfg;
        assert(attachIrqs());
        nxStagedClaim = true;
        nxIpccTrial = 2;
        nxCompleted = native_adsp_stats[0] = StLoaded;
        for (unsigned i=0; i<3; ++i) {
            if (load && i==2) {
                ack=true;
                assert(!sendLoadState() && nxLoadAopBase==2 && waits==1 && kicks==1 && !mailbox[16]);
                assert(!strcmp(reinterpret_cast<char *>(mailbox+17),
                               "{class: image, res: load_state, name: adsp, val: on}"));
                waits=kicks=0;
                ack=false;
            }
            ipccId=0;
            ipccIrq(nullptr);
        }
        assert(nxIpccAopAcks==3 && nxIpccAcks==3 && native_adsp_stats[2]==3);
        ipccId=0;
        recvReads=ipccClears=0;
        routeErrorId=261;
        routeErrorBits=4;
        duringWait=[] {};
    };
    prepare();
    assert(nxFinalIrqs() && transfers==1 && ipccClears==1 && recvReads==3);
    assert(!writes && !kicks && !shutdowns && !masked && unmasked==7);
    assert(strstr(receiptLog,"rc=0 irq=3/3 empty=0 aop=4 id=ffffffff wrote=1"));
    assert(nxLoadSummary(snapshot,sizeof snapshot)>0 && strstr(snapshot,"gate=pass post=63 delta=0"));
    assert(strstr(routeLog,"phase=5 why=0 line=261 flags=63 masked=65 reads=3"));
    assert(strstr(gateLog,"first=2 id=0 flags=63/67/73 waits=6 last=0 id=0 flags=63/63/73 ack=3/4"));
    prepare();
    maskedFlags=0x61;
    assert(nxFinalIrqs() && transfers==1 && ipccClears==1 && recvReads==3);
    assert(strstr(routeLog,"phase=5 why=0 line=261 flags=63 masked=61 reads=3"));
    assert(nxIpccAcks==4 && nxIpccAopAcks==4 && unmasked==7 && !writes && !kicks && !shutdowns);
    // A deasserted sample and NONE alone lack a completed transaction.
    for (unsigned n=0; n<6; ++n) {
        prepare();
        maskedFlags=0x61;
        if (n==0) ipccId=QCOM_IPCC_NONE;
        if (n==1) ipccId=0x30000;
        if (n==2) ipccId=0x30002;
        if (n==3) ipccId=0x40002;
        if (n==4) nxIpccEmpty=1;
        if (n==5) ++native_adsp_stats[2];
        assert(!nxFinalIrqs() && recvReads==unsigned(n<4) && !ipccClears && nxIpccAcks==3);
        assert(unmasked==5 && !writes && !kicks && !shutdowns);
        if (!n) assert(strstr(routeLog,"masked=61 reads=1") && strstr(receiptLog,"rc=-17 "));
    }
    constexpr unsigned samples[]={0x61u, 0x65u};
    // Replay 7736e9d: three interrupts, three AOP ACKs, live 67,
    // disabled 61 and a confirmed empty mailbox. No fourth ACK.
    auto drained = [&] {
        prepare(true);
        ipccId=QCOM_IPCC_NONE;
        maskedFlags=0x61;
    };
    drained();
    assert(nxFinalIrqs() && transfers==1 && waits==6 && unmasked==7 && !masked);
    assert(!ipccClears && recvReads==2 && nxIpccAcks==3 && nxIpccAopAcks==3);
    assert(!writes && !kicks && !shutdowns && !nxIpccEmpty && native_adsp_stats[2]==3);
    assert(strstr(routeLog,"phase=5 why=0 line=261 flags=63 masked=61 reads=2"));
    assert(strstr(receiptLog,"rc=0 irq=3/3 empty=0 aop=3 id=ffffffff wrote=0"));
    assert(strstr(gateLog,"flags=63/63/73 ack=3/3"));
    assert(strstr(loadLog,"mode=1 base=2 posted=1 completed=1"));
    const unsigned lastConfig=cfgReads;
    drained();
    NxAopReceipt stale{3,3};
    assert(nxCheckFinalIrqs(stale));
    ipccIrq(nullptr);
    assert(!nxFinishReceipt(stale,true) && !ipccClears);
    assert(nxLoadSummary(snapshot,sizeof snapshot)>0 && strstr(snapshot,"empty=0 gate=stop post=63 delta=5"));
    assert(!nxFinishReceipt(stale,true));
    for (unsigned n=0; n<5; ++n) {
        drained();
        if (n==0) afterGate=[] { ipccId=0; ipccIrq(nullptr); };
        if (n==1) afterGate=[] { ipccIrq(nullptr); };
        if (n==2) afterGate=[] { nxBlockSpi(kSpiRsc); };
        cfgDriftAt=lastConfig;
        if (n==3) duringConfig=[] { ++nxIpccEmpty; };
        if (n==4) duringConfig=[] { ++nxIpccAopAcks; };
        assert(!nxFinalIrqs() && transfers==1 && waits==6 && !writes && !kicks && !shutdowns);
        assert(nxLoadSummary(snapshot,sizeof snapshot)>0 && strstr(snapshot,"empty=0 gate=stop post=63"));
        if (n==1) assert(strstr(snapshot,"delta=5"));
        assert(strstr(receiptLog,"wrote=0") && ipccClears==unsigned(n==0));
        if (n>=3) assert(cfgReads==lastConfig);
    }
    constexpr unsigned drainFaults[]={1,2,3,4,5,6,8,9,10,11,12,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29};
    for (unsigned n : drainFaults) {
        drained();
        transferFault=n;
        assert(!nxFinalIrqs() && transfers==1 && waits==6 && !ipccClears && recvReads<=2);
        assert(!kicks && !writes && !shutdowns);
        if (n==20) assert(ipccId==0 && recvReads==2 && nxIpccAcks==3);
        if (n>=23) assert(!onRescan && recvReads==2);
    }
    for (unsigned n=0; n<6; ++n) {
        drained();
        if (n==0) maskedFlags=0x65;
        if (n==1) nxLoadAopBase=3;
        if (n==2) nxLoadAopBase=4;
        if (n==3) {ack=true; assert(!sendLoadState(false));}
        if (n==4) {ack=false; assert(sendLoadState()==-60); mailbox[16]=0; gQmp.state=QcomQmpOpen;}
        if (n==5) {mailbox[16]=1; assert(sendLoadState()==QcomQmpBusy); mailbox[16]=0;}
        if (n>=3) assert(nxLoadAopBase==UINT32_MAX);
        waits=kicks=0;
        assert(!nxFinalIrqs() && !ipccClears && recvReads==1 && unmasked==5 && nxIpccAcks==3);
        assert(strstr(receiptLog,!n ? "rc=-5 " : n<3 ? "rc=-16 " : "rc=-17 "));
    }
#ifdef NX_IPCC_PAIR
    // The polled path is an explicit choice within the same binary.
    // All IRQs here predate the request. Only an observed full post
    // followed by a real QMP completion and two NONEs can qualify.
    for (unsigned n=0; n<15; ++n) {
        GicModel::IpccCall gic;
        prepare();
        ack=true;
        nxAdaptiveClaim=n!=1;
        assert(!sendLoadState() && nxLoadAopBase==3 && gQmp.posted_bytes==QCOM_QMP_MESSAGE);
        assert(!mailbox[16] && waits==1 && kicks==1);
        waits=kicks=0;
        ipccId=QCOM_IPCC_NONE;
        gic.setup();
        gic.hide=n!=2;
        dist=&gic;
        if (n==3) gQmp.posted_bytes=0;
        if (n==4) gQmp.posted_bytes=QCOM_QMP_MESSAGE-1;
        if (n==5) ++nxIpccEmpty;
        if (n==6) ++nxLoadAopBase;
        if (n==7) mailbox[16]=1;
        if (n==8) { gic.phase=3; gic.fault=8; }
        if (n==9) transferFault=12;
        if (n==10) lateDelivery=[] { ipccIrq(nullptr); };
        if (n==11) lateDelivery=[] { ipccId=0; ipccIrq(nullptr); };
        if (n==12) lateDelivery=[] { routeErrorBits=4; };
        if (n==13) lateDelivery=[] { mailbox[16]=QCOM_QMP_MESSAGE; };
        if (n==14) lateDelivery=[] { nxWatchdogIrq(nullptr); };
        assert(nxFinalIrqs()==(n==0) && waits==6 && !writes && !kicks && !shutdowns);
        assert(ipccClears==unsigned(n==11) && transfers==unsigned(n!=7));
        assert(settledWaits==unsigned(n==0 || n>=10));
        if (!n) {
            assert(nxIpccAopAcks==3 && nxIpccAcks==3 && recvReads==2);
            assert(strstr(loadLog,"mode=2 base=3 posted=1 completed=1"));
            assert(strstr(receiptLog,"rc=0 irq=3/3 empty=0 aop=3 id=ffffffff wrote=0"));
            const auto reads=cfgReads;
            const int size=nxLoadSummary(snapshot,sizeof snapshot);
            assert(size>0 && !strcmp(snapshot,"load v=2 mode=2 receipt=0 phase=5 why=0 line=261 flags=63"
                                    " masked=61 reads=2 wrote=0 base=3 posted=1 irq=3 aop=3 empty=0"
                                    " gate=pass post=63 delta=0"));
            assert(nxLoadSummary(snapshot,size)==-EOVERFLOW && !snapshot[0]);
            assert(nxLoadSummary(snapshot,size+1)==size && cfgReads==reads && recvReads==2);
            assert(!ipccClears && !writes && !kicks);
        }
        if (n==1 || n==6) assert(strstr(receiptLog,"rc=-16 "));
        if (n==3 || n==4) assert(strstr(receiptLog,"rc=-18 "));
        if (n==8) assert(!GicModel::IpccCall::enabled());
        if (n>=10) {
            assert(nxLoadSummary(snapshot,sizeof snapshot)>0 && strstr(snapshot,"receipt=0 ") &&
                   strstr(snapshot,"empty=0 gate=stop "));
            if (n==10) assert(strstr(snapshot,"delta=5"));
            if (n==11) assert(strstr(snapshot,"delta=3"));
            if (n==12) assert(strstr(snapshot,"post=67 delta=0"));
        }
        dist=nullptr;
    }
    // Use the actual ArmCpu transfer with its lock and mocked GIC.
    for (unsigned n=0; n<8; ++n) {
        GicModel::IpccCall gic;
        drained();
        gic.setup();
        dist=&gic;
        gic.hide=n!=1;
        gic.rwp=5;
        if (n==2) { gic.phase=4; gic.fault=8; }  // pending during confirmation
        if (n==3) { gic.phase=4; gic.fault=16; } // racing dispatch
        if (n==4) { gic.phase=2; gic.fault=8; }  // reassert before unmask
        if (n==5) { gic.phase=3; gic.fault=8; }  // reassert after unmask
        if (n==6) transferFault=12;               // unexpected LPASS event
        if (n==7) { gic.phase=3; gic.fault=31; } // affinity drift
        assert(nxFinalIrqs()==(n==0) && transfers==1 && waits==6);
        assert(!ipccClears && nxIpccAcks==3 && nxIpccAopAcks==3 && !writes && !kicks && !shutdowns);
        assert(recvReads==((n>=1 && n<=3) ? 1u : 2u));
        assert(unmasked==(n ? 5u : 7u));
        if (!n) assert(strstr(gateLog,"flags=63/63/73 ack=3/3"));
        if (n==5) assert(strstr(routeLog,"phase=5 why=3 line=261 flags=67 masked=61 reads=2"));
        dist=nullptr;
    }
    // Pre-mask 63/67/73, three AOP deliveries, inactive 261. Model both
    // possible disabled levels. A stable level alone cannot pass the gate.
    for (unsigned route : samples) {
        GicModel::IpccCall gic;
        for (unsigned n=0; n<=9; ++n) {
            prepare();
            gic.setup();
            dist=&gic;
            gic.hide=(route==0x61);
            gic.rwp=5;
            if (n==1) ipccId=QCOM_IPCC_NONE;
            if (n==2) ipccId=0x30000;
            if (n==3) transferFault=12;
            if (n==4) { gic.phase=1; gic.fault=9; } // active after mask
            if (n==5) { gic.phase=4; gic.fault=8; } // pending bit changed
            if (n==6) { gic.phase=4; gic.fault=16; } // racing dispatch
            if (n==7) { gic.phase=2; gic.fault=8; } // stuck after ACK
            if (n==8) { gic.phase=3; gic.fault=8; } // reasserted after enable
            if (n==9) ++queued;
            assert(nxFinalIrqs()==(n==0) && transfers==1 && waits==6);
            assert(ipccClears==unsigned(!n || n>=7) && !writes && !kicks && !shutdowns);
            assert(nxIpccAcks==3+unsigned(!n || n==7 || n==8));
            assert(unmasked==(n ? 5u : 7u));
            assert(strstr(routeLog,n==4 ? "masked=0 reads=0" : (gic.hide ? "masked=61 " : "masked=65 ")));
            if (n==4) assert(strstr(receiptLog,"rc=-4 irq=3/3 empty=0 aop=3 id=ffffffff wrote=0"));
            if (n==1) assert(strstr(routeLog,"reads=1") && strstr(receiptLog,"id=ffffffff wrote=0"));
            if (n==3) assert(strstr(routeLog,"reads=2") && strstr(receiptLog,"id=30002 wrote=0"));
            if (!n) assert(strstr(gateLog,"flags=63/63/73 ack=3/4"));
            dist=nullptr;
        }
    }
    GicModel::IpccCall::current=nullptr;
    GicModel::serviceStore=nullptr;
#endif
    for (unsigned route : samples) {
        for (unsigned n=11; n<=19; ++n) {
            prepare();
            maskedFlags=route;
            transferFault=n;
            assert(!nxFinalIrqs() && transfers==1 && !ipccClears && unmasked==5);
            assert(!writes && !kicks && !shutdowns && nxIpccAcks==3 && nxIpccAopAcks==3);
            assert(recvReads==((n==11 || n==16) ? 0u : (n==12 || n==13) ? 2u : 1u));
            if (n==11) {
                assert(strstr(receiptLog,"rc=-4 irq=3/3 empty=0 aop=3 id=ffffffff wrote=0"));
                assert(strstr(routeLog,"phase=2 why=2 line=261 flags=0 masked=0 reads=0"));
            }
        }
    }
    // Give a delayed normal ISR priority, even on the last interval.
    prepare();
    duringWait=[] { if (waits==6) { ipccIrq(nullptr); routeErrorBits=0; } };
    assert(nxFinalIrqs() && waits==6 && !transfers && !receiptLog[0] && ipccClears==1);
    for (unsigned n=1; n<=10; ++n) {
        prepare();
        transferFault=n;
        assert(!nxFinalIrqs() && transfers==1 && !writes && !kicks && !shutdowns);
        assert(ipccClears==unsigned(n>=7));
        if (n==2) assert(ipccId==0x40002);
        if (n==3) assert(!recvReads && ipccId==0);
        if (n==7) assert(ipccId==0 && nxIpccAcks==3);
    }
    // Masked IPCC cannot wake the worker. The independent TCS1 ISR
    // still runs, and the QMP completion poll detects the reply.
    constexpr unsigned maskedFaults[]={2,4,7,8};
    for (unsigned n : maskedFaults) {
        prepare();
        transferFault=n;
        ack=true;
        assert(!nxFinalIrqs() && unmasked==5);
        const auto id=ipccId, cleared=ipccClears;
        nxStop();
        assert(masked==7 && !unmasked && shutdowns==1 && stopped[0]==kPasDtb);
        assert(clears==1 && !nxVoteInFlight && ipccId==id && ipccClears==cleared);
        if (n==4) {
            assert(!kicks && mailbox[16]==QCOM_QMP_MESSAGE && !mailbox[17]);
            assert(strstr(exitLog,"cleanup=-6 "));
        } else {
            assert(kicks==1 && !mailbox[16] && strstr(exitLog,"cleanup=0 "));
            assert(!strcmp(reinterpret_cast<char *>(mailbox + 17),
                           "{class: image, res: load_state, name: adsp, val: off}"));
        }
    }
    for (unsigned n=0; n<20; ++n) {
        prepare();
        if (n==0) ipccId=QCOM_IPCC_NONE;
        if (n==1) ipccId=0x40002;
        if (n==2) ipccId=0x30002;
        if (n==3) mailbox[16]=1;
        if (n==4) mailbox[4]=0;
        if (n==5) gQmp.box=0xfffffffc;
        if (n==6) gQmp.box_size=0xfffffff0;
        if (n==7) gQmp.state=QcomQmpSending;
        if (n==8) mailbox[14]^=4;
        if (n==9) nxIpccAopAcks=2;
        if (n==10) nxVoteInFlight=true;
        if (n==11) rsc[control]=active;
        if (n==12) rsc[touch]=0;
        if (n==13) levelWord^=1;
        if (n==14) duringWait=[] { ++native_adsp_stats[2]; };
        if (n==15) nxIpccPhase=IpccCleanup;
        if (n==16) nxCompleted=StDtb;
        if (n==17) routeErrorBits=12;
        if (n==18) nxIpccTrial=0;
        if (n==19) duringWait=[] { if (waits==2) routeErrorBits=8; else routeErrorBits=4; };
        assert(!nxFinalIrqs() && waits==6 && transfers==unsigned(n<3) && !writes && !ipccClears && !kicks);
        if (n==9) assert(nxLoadSummary(snapshot,sizeof snapshot)>0 &&
                        strstr(snapshot,"irq=3 aop=2 empty=0 gate=stop post=0 delta=0"));
        assert(recvReads==unsigned(n<3));
    }
    // Never write load_state to an old, truncated or unacknowledged
    // mailbox, even if the channel state cached by the AP is Open.
    constexpr unsigned fields[]={0,1,3,4,5,6,9,10,11,12,13,14};
    for (const auto i : fields) {
        prepare();
        mailbox[i]^=4;
        assert(sendLoadState()==QcomQmpBusy && !kicks && !waits);
        assert(!nxFinalIrqs() && !transfers && !recvReads && !ipccClears);
        nxStop();
        assert(shutdowns==1 && clears==1 && !kicks && !mailbox[16] && !mailbox[17]);
        assert(strstr(exitLog,"cleanup=-6 "));
    }
}
void onlineVotes() {
    auto seal = [](unsigned irq, unsigned a, unsigned b) {
        reset();
        rsc[irqEnable] = irq;
        rsc[irqStatus] = 0;
        rsc[wcn] = a;
        rsc[touch] = b;
        nxRscHandoff = {rsc[0], rsc[3], irq, a, b};
        nxIpccInherited = ipccCfg;
    };
    // All states admitted by WLAN must survive TCS1's temporary IRQ
    // mask, including the case where TCS1 was already enabled.
    for (unsigned irq = 1; irq <= 3; irq += 2) {
        for (unsigned wait = 0; wait < 4; ++wait) {
            const unsigned a = wait & 1, b = wait & 2 ? 7u : 0u;
            seal(irq, a, b);
            assert(attachIrqs() && !vote(5, 6) && !vote(0, 0));
            assert(!nxVoteInFlight && rsc[irqEnable] == irq && !rsc[irqStatus] &&
                   rsc[wcn] == a && rsc[touch] == b && clears == 2);
        }
    }
    // Stable changes evade a double read if each transaction adopts
    // its own new baseline. Change only one field while the slot is idle.
    constexpr struct { unsigned reg, delta; } faults[] = {
        {0, 1}, {3, 1u << 12}, {irqEnable, 2}, {irqEnable, 4},
        {irqStatus, 4}, {wcn, 1}, {touch, 7}
    };
    for (const auto &fault : faults) {
        for (unsigned when = 0; when < 4; ++when) {
            seal(1, 1, 7);
            if (when) assert(attachIrqs());
            if (when >= 2) assert(!vote(5, 6));
            rsc[fault.reg] ^= fault.delta;
            const unsigned before = writes, acks = clears;
            if (!when) {
                assert(!nxDoorbellsAvailable() && native_adsp_stats[0] == -StRails);
                assert(!attaches && !enables);
            } else if (when == 1) assert(vote(5, 6) == -16);
            else if (when == 2) assert(vote(0, 0) == -16);
            else {
                nxCompleted = StRails;
                assert(nxReleasePower() == -StRails && !kicks);
            }
            assert(writes == before && clears == acks && !nxVoteInFlight);
        }
    }
}
void rscV3Checks() {
    auto phone=[] {
        reset();
        gatedPending=true;
        rsc[irqEnable]=1; rsc[irqStatus]=0;
        nxRscHandoff={rsc[0],rsc[3],1,1,7};
        nxIpccInherited=ipccCfg;
        gLcx.level_count=8;
        gLmx.level_count=5;
        assert(attachIrqs());
    };
    // Exercise independent hazards, then both together. Never drop
    // IRQ_ENABLE[1] while IRQ_STATUS[1] is still needed for ownership.
    for (unsigned mode=0; mode<4; ++mode) {
        phone();
        gatedPending=mode&1;
        result=(mode&2)?TriggeredDone:Issued;
        delayedReads=3;
        assert(!vote(7,4) && !vote(0,0));
        assert(triggers==2 && rearms==2 && unmasked==7 && clears==2 && delays==24);
        assert(!nx_rsc_failure[0] && !nxVoteInFlight && rsc[irqEnable]==1 && !rsc[irqStatus]);
        assert(rsc[wcn]==1 && rsc[touch]==7 && native_adsp_stats[15]==0x20000);
    }
    const unsigned unsafe[]={1,0x100,0x101,0x10001,0x10103,UINT32_MAX};
    for (unsigned v:unsafe) {
        phone();
        rsc[cmd1]=v;
        assert(vote(7,4)==-5 && !writes && !triggers && !clears);
        assert(nx_rsc_failure[0]==NxVoteTrace::Inherited && nx_rsc_failure[6]==v);
    }
    const Result faults[]={LostIrq,TriggeredOnly,UnknownBit,MissingIssued,Duplicate,LostPending};
    for (Result fault:faults) {
        phone();
        rsc[cmd0]=rsc[cmd1]=0x10101;
        result=fault;
        const bool timeout=(fault==LostIrq || fault==TriggeredOnly);
        assert(vote(7,4)==(timeout?-60:-5) && triggers==1 && !clears && !rearms && nxVoteInFlight);
        assert(nx_rsc_failure[0]==NxVoteTrace::Wait);
        assert(nx_rsc_failure[1]==(fault==LostIrq ? 0x8407u : 0x18407u));
        if (fault==UnknownBit) assert(nx_rsc_failure[5]==0x10103 && nx_rsc_failure[6]==complete);
        if (fault==LostPending) assert(nx_rsc_failure[2]==3 && !nx_rsc_failure[3]);
        const unsigned before=writes;
        assert(vote(0,0)==-16 && writes==before && nx_rsc_failure[0]==NxVoteTrace::Wait);
    }
    phone();
    delayedReads=33;
    assert(vote(7,4)==-5 && !triggers && !clears && delays==32 && nxVoteInFlight);
    assert(nx_rsc_failure[0]==NxVoteTrace::Program && nx_rsc_failure[7]==0xfc4 && !nx_rsc_failure[8]);
    phone();
    maskFail=true;
    assert(vote(7,4)==-5 && !clears && !rearms && nxBlocked() && !gRscDone);
    phone();
    rearmFail=true;
    assert(vote(7,4)==-5 && clears==1 && !rearms && !(unmasked&1) && nxVoteInFlight);
    assert(nx_rsc_failure[0]==NxVoteTrace::Rearm && rsc[irqEnable]==1 && vote(0,0)==-16);
}
void voteChecks() {
    // The actual phone retains 1/0/7. The trigger and acknowledge may
    // not touch TCS0/2 even if the peer changes during the second pass.
    for (unsigned wait=0;wait<4;++wait) {
        reset();
        rsc[irqEnable]=1; rsc[irqStatus]=0;
        const unsigned a=(wait&1)?1u:0u,b=(wait&2)?7u:0u;
        rsc[wcn]=a; rsc[touch]=b;
        assert(attachIrqs() && !vote(5,6) && !vote(0,0));
        assert(!nxRscIrqPair && rsc[irqEnable]==1 && !rsc[irqStatus] &&
               rsc[wcn]==a && rsc[touch]==b && !rsc[slotWait]);
    }
    // A stable but wrong TCS1 value in both passes is just as unsafe as
    // a change between them. No write or W1C may follow either fault.
    constexpr unsigned own[]={slotWait,control,status,enable};
    for (unsigned reg : own) {
        for (unsigned when=1;when<=14;++when) {
            reset();
            rsc[irqEnable]=3; rsc[irqStatus]=0;
            assert(attachIrqs());
            slotFault=reg; slotAt=when;
            assert(vote(5,6)<0 && slotPasses>=when && writes==writesAtChange);
            if (when<=2) assert(!writes && !nxVoteInFlight);
            else assert(nxVoteInFlight && vote(0,0)==-16 && writes==writesAtChange);
            if (when<=10) assert(!clears);
            assert(rsc[wcn]==1 && rsc[touch]==7);
        }
    }
    constexpr unsigned neighbors[]={3,wcn,wcn+1,wcn+2,wcn+3,touch,touch+1,touch+2,touch+3};
    for (unsigned reg : neighbors) {
        reset();
        assert(attachIrqs());
        rsc[reg]=UINT32_MAX;
        assert(vote(5,6)==-16 && !writes && !clears && !nxVoteInFlight);
        for (unsigned when=2;when<=14;++when) {
            reset();
            assert(attachIrqs());
            peerFault=reg; peerAt=when;
            peerChange=reg==3?(1u<<12):reg==touch?7:1;
            assert(vote(5,6)<0 && peerReads>=when);
            if (when==2) assert(!writes && !nxVoteInFlight);
            else assert(nxVoteInFlight);
            if (when<=10) assert(!clears);
            const unsigned before=writes;
            if (when>2) assert(vote(0,0)==-16 && before==writes);
        }
    }
    // A foreign change can be masked at the RSC. Recheck the shared
    // IRQ word before mirroring even a seemingly valid own interrupt.
    for (unsigned change=0;change<3;++change) {
        reset();
        assert(attachIrqs());
        gRscIrqBits=2;
        nxRscIrqPair=6|(3u<<8);
        rsc[irqEnable]=change==1?2:6;
        rsc[irqStatus]=change==2?0x103:change==0?2:3;
        rscIrq(nullptr);
        assert(nxBlocked() && !writes && !clears && !gRscDone);
    }
    const unsigned inherited[] = {slotWait, control, status, enable, irqEnable, irqStatus, cmd0, cmd1};
    for (unsigned reg : inherited) {
        reset();
        assert(attachIrqs());
        rsc[reg] = UINT32_MAX;
        assert(vote(5, 6) < 0 && !writes && !clears && !nxVoteInFlight);
    }
    for (unsigned i = 0; i < 5; ++i) {
        reset();
        assert(attachIrqs());
        if (i == 0) gLcx.address = gLmx.address;
        if (i == 1) gLcx.address = 0x30012;
        if (i == 2) gLmx.address = 0x40018;
        assert(vote(i == 3 ? 16 : i == 4 ? 0 : 5, 6) == -22 && !writes);
    }
    reset();
    assert(attachIrqs());
    assert(vote(6, 6) == -22 && vote(5, 7) == -22 && !writes);
    gLayout = qcom_rsc_layout(0x20000);
    assert(vote(5, 6) == -16 && !writes);
    // Faults between issue and completion never authorize a clear.
    const unsigned corrupt[] = {irqEnable, irqStatus, slotWait, control, status, enable,
                                cmd0 - 3, cmd0 - 2, cmd0 - 1, cmd0, cmd1 - 3, cmd1 - 2, cmd1 - 1, cmd1};
    for (unsigned reg : corrupt) {
        reset();
        assert(attachIrqs());
        result = BadRead;
        badReg = reg;
        assert(vote(5, 6) < 0 && !clears && nxVoteInFlight);
        if (reg == irqStatus || reg == irqEnable) assert(masked == 2 && !gRscDone);
        const unsigned before = writes;
        assert(vote(0, 0) == -16 && writes == before);
    }
    const Result changes[] = {Foreign, ChangedMask, LostPending};
    for (Result change : changes) {
        reset();
        result = change;
        assert(attachIrqs() && vote(5, 6) < 0 && nxVoteInFlight && !clears);
        if (change == Foreign) assert(rsc[irqStatus] == 7 && masked == 2);
        if (change == ChangedMask) assert(rsc[irqEnable]==2);
    }
    // The legacy mask can start with or without TCS1 enabled. Lose one
    // state-changing write at each step, including the final W1C/restore.
    for (uint32_t initial = 4; initial <= 6; initial += 2) {
        reset();
        rsc[irqEnable] = initial;
        assert(attachIrqs() && !vote(5, 6));
        const unsigned total = writes;
        for (unsigned step = 2; step <= total; ++step) {
            reset();
            rsc[irqEnable] = initial;
            failWrite = step;
            assert(attachIrqs() && vote(5, 6) < 0 && nxVoteInFlight);
            assert(writes == step);
            assert(vote(0, 0) == -16 && writes == step);
        }
    }
    for (unsigned initial = 0; initial < 8; ++initial) {
        reset();
        rsc[irqEnable] = initial;
        rsc[irqStatus] = ~initial & 5u; // preserve other masked completions
        result = Issued;
        assert(attachIrqs());
        for (unsigned n = 0; n < 4; ++n) {
            assert(!vote(n & 1 ? 0 : 5, n & 1 ? 0 : 6));
            assert(rsc[irqEnable] == initial && rsc[irqStatus] == (~initial & 5u));
            assert(clears == n + 1 && !rsc[slotWait] && !rsc[control] && !rsc[enable]);
            assert(!gRscDone && !gRscIrqBits && !nxVoteInFlight && !(native_adsp_stats[15] & 0x8000));
        }
    }
}
void smpEvents() {
    QcomSmp2p remote{};
    auto begin = [&](int stage) {
        reset();
        assert(attachIrqs());
        qcom_smp2p_init_out(&remote, incoming, 2, 0);
        if (stage >= StStarted) assert(nxWatchdog.beginStart() && nxWatchdog.started());
        qcom_smp2p_init_out(&gP2p, outgoing, 0, 2);
        gP2p.in = incoming;
        nxCompleted = native_adsp_stats[0] = stage;
    };
    // The QMP wait can service multiple doorbells before the next nxCanLoad.
    // Its gSlave veto must survive a peer reverting to zero, with no reply.
    const uint32_t earlySignals[] = {kReady, kHandover, kFatal, 1u << 31};
    for (uint32_t early : earlySignals) {
        begin(StDoorbells);
        assert(!qcom_smp2p_add_entry(&remote, "slave-kernel"));
        incoming[4] = QCOM_SMP2P_FLAG_RESTART_DONE;
        assert(qcom_smp2p_update(&remote, 0, early, early));
        assert(!nxClientEvents(kEvSmp2p));
        assert(qcom_smp2p_update(&remote, 0, early, 0));
        assert(!nxClientEvents(kEvSmp2p));
        assert(gSlave == early && uint32_t(native_adsp_stats[3]) == early);
        assert(!gP2p.negotiated && !gP2p.seen_entries && !smpKicks && !outgoing[4]);
        assert(!gHandedOver && !writes && !smemReads);
    }
    for (unsigned fault = 0; fault < 6; ++fault) {
        begin(StStarted);
        // A peer may announce a valid header before adding slave-kernel.
        assert(!nxClientEvents(kEvSmp2p));
        assert(gP2p.negotiated && !gP2p.seen_entries && !nxSmp2pPaused);
        assert(!qcom_smp2p_add_entry(&remote, "slave-kernel"));
        assert(qcom_smp2p_update(&remote, 0, kReady, kReady));
        assert(!nxClientEvents(kEvSmp2p) && gSlave == kReady && gP2p.seen_entries == 1);
        assert(nxWatchdog.ready());
        nxCompleted = native_adsp_stats[0] = StChannel;
        uint32_t saved[QCOM_SMP2P_ITEM_BYTES / 4];
        memcpy(saved, incoming, sizeof saved);
        assert(qcom_smp2p_update(&remote, 0, kHandover, kHandover));
        if (fault == 0) incoming[0] = 0;
        if (fault == 1) incoming[2] = 0;
        if (fault == 2) incoming[3] = 0xffff0001;
        if (fault == 3 || fault == 5) incoming[3] = QCOM_SMP2P_MAX_ENTRIES;
        if (fault == 4) {
            incoming[5] = 0;
            assert(qcom_smp2p_add_entry(&remote, "slave-kernel") == 1);
            assert(qcom_smp2p_update(&remote, 1, kHandover, kHandover));
        }
        incoming[4] = QCOM_SMP2P_FLAG_RESTART_DONE;
        assert(!nxClientEvents(kEvSmp2p | kEvGlink));
        assert(nxSmp2pPaused && nxClientPending && native_adsp_stats[3] == -1);
        assert(!nxClientEvents(kEvSmp2p) && interruptions == 1);
        assert(gSlave == kReady && native_adsp_stats[0] == StChannel && !shutdowns);
        assert(!gHandedOver && !writes && !smpKicks && !outgoing[4]);
        memcpy(incoming, saved, sizeof saved);
        // A timer is not evidence that the slot has recovered.
        assert(!nxClientEvents(kEvSend) && nxSmp2pPaused);
        const uint32_t next = kHandover | (fault == 5 ? kFatal : 0);
        assert(qcom_smp2p_update(&remote, 0, next, next));
        if (fault == 5) {
            assert(!nxClientEvents(kEvSmp2p));
            assert(native_adsp_stats[0] == -StReady && !gHandedOver && !writes && smemReads == 1);
            continue;
        }
        assert(nxClientEvents(kEvSmp2p));
        assert(!nxSmp2pPaused && !nxClientPending && gSlave == (kReady | kHandover));
        assert(gHandedOver && clears == 1 && native_adsp_stats[0] == StChannel);
        assert(!nxClientEvents(kEvSmp2p) && clears == 1);
        assert(nxClientEvents(kEvSend));
    }
}
void watchdogChecks() {
    using W = nx_adsp::Watchdog;
    // No IRQ claim if inherited PDC state is ambiguous. If it changes
    // during registration, mask only lines that we actually registered.
    for (unsigned n = 1; n <= 7; ++n) {
        for (unsigned type = 0; type < 2; ++type) {
            reset();
            (type ? pdcChange : pdcFail) = n;
            const unsigned count = n > 3 ? 3 : n - 1;
            assert(!attachIrqs() && !gIrq && !enables && attaches == count);
            assert(native_adsp_stats[1] == (type ? -ENOTSUP : -EIO));
            nxStop();
            assert(!pdc && masked == (1u << count) - 1 && !writes && !shutdowns && !kicks);
        }
    }
    for (unsigned id : nx_adsp::IrqSurvey::ids) {
        reset();
        enableFail = id;
        assert(!attachIrqs() && !enables && native_adsp_stats[1] == -12);
        nxStop();
        assert(masked == 7 && !writes && !shutdowns);
        for (unsigned bit = 1; bit <= 64; bit <<= 1) {
            reset();
            routeErrorId = id;
            routeErrorBits = bit;
            assert(!attachIrqs() && !enables && native_adsp_stats[1] == -EBUSY);
            nxStop();
            assert(masked == (id == 261 ? 1u : id == 37 ? 3u : 7u));
        }
    }
    reset();
    wdogError = 33;
    assert(!attachIrqs() && attaches == 3 && !enables && native_adsp_stats[1] == 33);
    nxStop();
    assert(masked == 3 && !irqCallback);
    reset();
    badAttach = 518; badFlags = 0xa003;
    assert(!attachIrqs() && !enables && nxWatchdog.state() == W::Rejected);
    nxStop();
    assert(masked == 7 && !writes);
    badAttach = 0;
    reset();
    attachEdge = true;
    assert(!attachIrqs() && !enables && nxWatchdog.state() == W::EarlyEdge);
    nxStop();
    assert(masked == 7 && !shutdowns && !writes);
    for (unsigned n = 0; n < 4; ++n) {
        reset();
        assert(attachIrqs() && irqCallback && gIrq);
        if (n >= 1) assert(nxWatchdog.beginStart());
        if (n >= 2) assert(nxWatchdog.started());
        if (n == 3) assert(nxWatchdog.ready());
        nxCompleted = native_adsp_stats[0] = n == 0 ? StDoorbells : n == 3 ? StChannel : StStarted;
        irqCallback(nullptr);
        assert(gPending == kEvWdog && !writes && !shutdowns && !masked && !nxBlocked());
        gPending = 0;
        irqCallback(nullptr);
        assert(!gPending);
        assert(!nxClientEvents(kEvWdog | kEvSmp2p | kEvGlink | kEvSend));
        assert(native_adsp_stats[0] == -StDoorbells && !gHandedOver && !writes && !nxClientPending);
        ack = true;
        nxStop();
        assert(nxWatchdog.state() == (n == 0 ? W::EarlyEdge : W::Fault));
        assert(masked == 7 && shutdowns == (n ? 2u : 0u) && clears == (n ? 1u : 0u));
        if (n) assert(stopped[0] == kPasAdsp && stopped[1] == kPasDtb);
    }
    reset();
    pdcVersion = 0x30100; pdcConfig = 6;
    assert(attachIrqs());
    cleanupEdge = true;
    pasError = kPasAdsp;
    nxCompleted = StChannel;
    nxStop();
    assert(nxWatchdog.state() == W::CleanupEdge && !gPending && shutdowns == 1 && !writes && !kicks);
    reset();
    assert(attachIrqs());
    maskError = true;
    nxStop();
    assert(nxWatchdog.state() == W::Cleanup);
    irqCallback(nullptr);
    assert(nxWatchdog.state() == W::CleanupEdge && !gPending);
    reset();
    assert(attachIrqs());
    loseMask = true;
    nxStop();
    assert(nxWatchdog.state() == W::Cleanup && (unmasked & 4));
}
void recovery() {
    for (int last = StDoorbells; last <= StChannel; ++last) {
        reset();
        assert(attachIrqs());
        nxCompleted = last;
        fail(StReady, -60);
        ack = true;
        assert(!nxReleasePower());
        assert(shutdowns == unsigned(last >= StStarted) + unsigned(last >= StDtb));
        if (shutdowns == 2) assert(stopped[0] == kPasAdsp);
        if (shutdowns) assert(stopped[shutdowns - 1] == kPasDtb);
        assert(clears == unsigned(last >= StRails) && kicks == unsigned(last >= StLoadState));
        if (kicks) assert(!strcmp(reinterpret_cast<char *>(mailbox + 17),
                                 "{class: image, res: load_state, name: adsp, val: off}"));
        assert(native_adsp_stats[0] == -StReady && native_adsp_stats[1] == -60);
    }
    for (unsigned i = 0; i < 2; ++i) {
        reset();
        nxCompleted = StGlink;
        pasError = i ? kPasDtb : kPasAdsp;
        assert(nxReleasePower() == (i ? -StDtb : -StStarted));
        assert(shutdowns == i + 1 && !writes && !kicks);
    }
    reset();
    nxCompleted = StStarted;
    gHandedOver = ack = true;
    assert(!nxReleasePower() && shutdowns == 2 && !writes && kicks == 1);
    reset();
    nxCompleted = StLoadState;
    nxVoteInFlight = true;
    assert(nxReleasePower() == -StRails && !writes && !kicks);
    reset();
    nxCompleted = StRails;
    result = LostIrq;
    assert(attachIrqs() && nxReleasePower() == -StRails && nxVoteInFlight && !clears && !kicks);
    reset();
    nxCompleted = StLoadState;
    assert(nxReleasePower() == -StLoadState && kicks == 1 && gQmp.state == QcomQmpSending);
    reset();
    nxCompleted = StDoorbells;
    assert(sendLoadState() == -60 && !nxReleasePower() && kicks == 1 && gQmp.state == QcomQmpSending);
    reset();
    assert(attachIrqs());
    QcomSmp2p remote = {};
    qcom_smp2p_init_out(&remote, incoming, 2, 0);
    qcom_smp2p_init_out(&gP2p, outgoing, 0, 2);
    gP2p.in = incoming;
    assert(!qcom_smp2p_add_entry(&remote, "slave-kernel"));
    assert(qcom_smp2p_update(&remote, 0, kFatal | kHandover, kFatal | kHandover));
    nxCompleted = native_adsp_stats[0] = StChannel;
    serviceSmp2p();
    assert(native_adsp_stats[0] == -StReady && !writes && !gHandedOver && smemReads == 1);
    ack = true;
    const unsigned before = batteryStops;
    nxStop();
    assert(batteryStops == before + 1);
    assert(masked == 7 && releases == 2 && !gIrq && shutdowns == 2 && clears == 1 && kicks == 1);
}
#endif
int main() {
    reset();
    ack = true;
    assert(sendLoadState() == 0 && gQmp.state == QcomQmpOpen && kicks == 1 && waits == 1);
    reset();
    assert(sendLoadState() == -60 && kicks == 1 && waits == 1);
#if NX729J_ADSP
    assert(mailbox[16] == QCOM_QMP_MESSAGE && gQmp.state == QcomQmpSending);
    assert(!strcmp(reinterpret_cast<char *>(mailbox + 17), "{class: image, res: load_state, name: adsp, val: on}"));
    assert(sendLoadState() == QcomQmpBusy && waits == 1 && kicks == 1);
    reset();
    mailbox[16] = 5;
    mailbox[17] = 0x12345678;
    assert(sendLoadState() == QcomQmpBusy && !kicks && !waits);
    assert(mailbox[16] == 5 && mailbox[17] == 0x12345678);
    ipccModes();
    onlineMailbox();
    finalIrqs();
    pendingAop();
    reset();
    armcpu_spi_attach = nullptr;
    assert(attachIrqs() && gIrq && unmasked == 7); // NX uses the masked registration API
    reset();
    armcpu_spi_mask = nullptr;
    assert(!attachIrqs() && !attaches && !enables && !gIrq);
    reset();
    for (unsigned id : nx_adsp::IrqSurvey::ids) {
        blockedIrq = id;
        assert(!attachIrqs() && !attaches && !enables && !gIrq && native_adsp_stats[1] == -16);
        reset();
    }
    blockedIrq = 0;
    const unsigned invalid[] = {0, 1, 2, 7, 0x10003, UINT32_MAX};
    for (unsigned flag : invalid) {
        badFlags = flag;
        for (unsigned n = 0; n < 2; ++n) {
            badAttach = n ? 37 : 261;
            assert(!attachIrqs() && attaches == 3 && !enables && !gIrq && native_adsp_stats[1] == -5);
            nxStop();
            assert(masked == 7 && !writes && !kicks);
            reset();
        }
    }
    badAttach = 0;
    ipccError = 31;
    assert(!attachIrqs() && !enables && !gIrq && attaches == 1 && native_adsp_stats[1] == 31);
    reset();
    rscError = 32;
    assert(!attachIrqs() && !enables && !gIrq && attaches == 2 && native_adsp_stats[1] == 32);
    assert(vote(5, 6) == -16 && !writes);
    nxStop();
    assert(masked == 1 && !writes && !kicks);
    reset();
    assert(attachIrqs());
    rsc[irqStatus] |= 4;
    rscIrq(nullptr);
    assert(masked == 2 && nxBlocked() && !writes && !clears && rsc[irqStatus] == 5);
    assert(vote(5, 6) == -16 && !writes);
    reset();
    assert(attachIrqs());
    ipccId = qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);
    ipccIrq(nullptr);
    assert(!masked && ipccClears == 1 && (gPending & kEvSmp2p));
    ipccId = 0x40002;
    ipccIrq(nullptr);
    assert(masked == 1 && nxBlocked() && ipccClears == 1 && ipccId == 0x40002);
    for (unsigned i = 0; i < 8; ++i) {
        reset();
        if (i == 0) rsc[0] = 0x40000;
        if (i == 1) rsc[enable] = 8;
        if (i == 2) rsc[irqStatus] |= 2;
        if (i == 3) rsc[status] = 0;
        if (i == 4) rsc[irqStatus] |= 4;
        if (i == 5) rsc[slotWait] = 1;
        if (i == 6) rsc[control] = active;
        if (i == 7) rsc[control] = triggered;
        assert(!attachIrqs() && !attaches && !enables && native_adsp_stats[0] == -StRails);
        gIrq = true;
        assert(vote(5, 6) == -16 && !writes);
    }
    for (unsigned i = 0; i < 2; ++i) {
        reset();
        if (i) { rsc[irqEnable] |= 2; result = Delayed; }
        assert(attachIrqs() && gIrq && enables == 3);
        wake(kEvSmp2p | kEvGlink);
        assert(!vote(5, 6) && !nxVoteInFlight && !gRscIrqBits);
        assert(now == (i ? 30u : 10u) && clears == 1 && !rsc[control] && !rsc[enable]);
        assert(rsc[irqStatus] == 1 && rsc[irqEnable] == (i ? 6u : 4u));
        assert(gPending == (kEvSmp2p | kEvGlink));
        assert(!vote(0, 0) && clears == 2 && !rsc[enable]);
    }
    const Result failures[] = {LostIrq, Busy, Incomplete0, Incomplete1};
    for (Result failure : failures) {
        reset();
        result = failure;
        assert(attachIrqs());
        // An old IRQ or completed command by itself cannot authorize cleanup.
        gRscDone = 2;
        rsc[cmd0] = rsc[cmd1] = complete;
        wake(kEvSmp2p);
        assert(vote(5, 6) == -60 && now == 100 && nxVoteInFlight && gRscIrqBits == 2);
        assert(!clears && rsc[enable] == 3 && rsc[control] && rsc[irqStatus] == 3);
        assert(gPending == kEvSmp2p && (native_adsp_stats[15] & 0x8000));
        // Even a delayed IRQ may only mask its own interrupt.
        if (failure == LostIrq) rscIrq(nullptr);
        assert(rsc[irqEnable] == 6 && rsc[irqStatus] == 3 && !clears && !(unmasked & 1));
        const unsigned count = writes;
        assert(vote(0, 0) == -16 && writes == count && rsc[enable] == 3);
    }
    onlineVotes();
    rscV3Checks();
    voteChecks();
    smpEvents();
    watchdogChecks();
    recovery();
#else
    assert(!mailbox[16] && gQmp.state == QcomQmpOpen);
    reset();
    assert(attachIrqs() && !vote(5, 6));
#endif
}
