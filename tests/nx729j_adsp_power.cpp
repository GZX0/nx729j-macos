// SPDX-License-Identifier: BSD-2-Clause-Patent
// Feed the board IRQ, RPMh and load_state code simulated MMIO and deadlines.
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "NxAdspLayout.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmp2p.h"
#include "NxSurveyConstants.inc"

constexpr unsigned irqEnable = 0xd00 / 4, irqStatus = 0xd04 / 4, irqClear = 0xd08 / 4;
constexpr unsigned control = 0xfc4 / 4, status = 0xfc8 / 4, enable = 0xfcc / 4;
constexpr unsigned cmd0 = 0xfe0 / 4, cmd1 = 0xff8 / 4, complete = 1u << 16;
struct Window {} gRsc, gIpcc, gSmemW, gAoss, gMutex;
uint32_t rsc[0x1000 / 4], mailbox[0x400 / 4];
QcomRscLayout gLayout;
QcomQmp gQmp;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone;
int32_t native_adsp_stats[16];
unsigned writes, clears, enables, ipccError, rscError, attaches, kicks, waits;
unsigned masked, ipccId, ipccClears, shutdowns, pasError, stopped[2], releases, smemReads;
QcomSmp2p gP2p;
uint32_t incoming[QCOM_SMP2P_ITEM_BYTES / 4], outgoing[QCOM_SMP2P_ITEM_BYTES / 4];
bool gGlinkStarted;
int nxCompleted, gSmem, gPart, gDtbImage, gAdspImage;
bool ack;
uint64_t now;
enum Result { Success, LostIrq, Busy, Incomplete0, Incomplete1, Delayed } result;

uint32_t rd(const Window &w, uint64_t at) {
    if (&w == &gIpcc) { assert(at == QCOM_IPCC_RECV_ID); return ipccId; }
    assert(&w == &gRsc && !(at & 3) && at < sizeof rsc);
    return rsc[at / 4];
}
void wr(const Window &w, uint64_t at, uint32_t value) {
    if (&w == &gIpcc) {
        if (at == QCOM_IPCC_RECV_CLEAR) {
            assert(value == ipccId);
            ipccId = QCOM_IPCC_NONE;
            ++ipccClears;
            return;
        }
        assert(at == QCOM_IPCC_RECV_ENABLE);
        ++enables;
        return;
    }
    assert(&w == &gRsc && !(at & 3) && at < sizeof rsc);
    ++writes;
    rsc[at / 4] = value;
    if (at / 4 == irqClear) {
        assert(value == 2);
#if NX729J_ADSP
        assert((rsc[status] & 1) && rsc[cmd0] == complete && rsc[cmd1] == complete);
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
void unmap(Window &) {}
void IOLog(const char *, ...) {}
bool scmOk(bool success) { return success; }
bool scm(unsigned command, unsigned args, unsigned pas, unsigned b, unsigned c) {
    assert(command == QCOM_SCM_PAS_SHUTDOWN && args == 1 && !b && !c && shutdowns < 2 && !writes && !kicks);
    stopped[shutdowns++] = pas;
    return pas != pasError;
}
int maskSpi(uint32_t spi, bool mask) {
    assert(mask && (spi == 32 + kSpiIpcc || spi == 32 + kSpiRsc));
    masked |= spi == 32 + kSpiIpcc ? 1u : 2u;
    return 0;
}
auto armcpu_spi_mask = maskSpi;
int attach(uint32_t spi, bool, void (*)(void *), void *, uint32_t *, uint64_t *) {
    ++attaches;
    assert(spi == 32 + 229 || spi == 32 + 5);
    return spi == 32 + 229 ? ipccError : rscError;
}
auto armcpu_spi_attach = attach;
constexpr int kIOReturnNotReady = -10, kMillisecondScale = 1000000;
void IOSleep(unsigned) { abort(); }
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
void nxBatteryInterrupted() { ++interruptions; }
void nxBatteryStopped() { ++batteryStops; }
#endif
#include "NxPower.inc"

uint32_t waitEvents(uint32_t ms) {
    const uint64_t start = now;
    now += ms;
    if (!(rsc[irqStatus] & 2)) {
        rsc[irqStatus] |= 2;
        if (result != Busy) rsc[status] = 1;
        if (result != Incomplete0) rsc[cmd0] = complete;
        if (result != Incomplete1 && result != Delayed) rsc[cmd1] = complete;
        if (result != LostIrq) rscIrq(nullptr);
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
    ipccId = QCOM_IPCC_NONE;
    nxCompleted = 0;
    gIrq = ack = gHandedOver = gGlinkStarted = false;
    smpKicks = gSlave = 0;
    result = Success;
    armcpu_spi_attach = attach;
    rsc[0] = 0x30000;
    rsc[irqEnable] = 4;
    rsc[irqStatus] = rsc[status] = 1;
    gLayout = qcom_rsc_layout(rsc[0]);
#if NX729J_ADSP
    nxSmp2pPaused = nxClientPending = false;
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
}
#if NX729J_ADSP
void smpEvents() {
    QcomSmp2p remote{};
    auto begin = [&](int stage) {
        reset();
        assert(attachIrqs());
        qcom_smp2p_init_out(&remote, incoming, 2, 0);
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
    assert(masked == 3 && releases == 2 && !gIrq && shutdowns == 2 && clears == 1 && kicks == 1);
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
    reset();
    armcpu_spi_attach = nullptr;
    assert(!attachIrqs() && native_adsp_stats[0] == -StDoorbells && !enables && !gIrq);
    reset();
    armcpu_spi_mask = nullptr;
    assert(!attachIrqs() && !attaches && !enables && !gIrq);
    reset();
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
    for (unsigned i = 0; i < 5; ++i) {
        reset();
        if (i == 0) rsc[0] = 0x40000;
        if (i == 1) rsc[enable] = 8;
        if (i == 2) rsc[irqStatus] |= 2;
        if (i == 3) rsc[status] = 0;
        if (i == 4) rsc[irqStatus] |= 4;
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
        wake(kEvSmp2p);
        assert(vote(5, 6) == -60 && now == 100 && nxVoteInFlight && gRscIrqBits == 2);
        assert(!clears && rsc[enable] == 3 && rsc[control] && rsc[irqStatus] == 3);
        assert(gPending == kEvSmp2p && (native_adsp_stats[15] & 0x8000));
        // Even a delayed IRQ may only mask its own interrupt.
        if (failure == LostIrq) rscIrq(nullptr);
        assert(rsc[irqEnable] == 4 && rsc[irqStatus] == 3 && !clears);
        const unsigned count = writes;
        assert(vote(0, 0) == -16 && writes == count && rsc[enable] == 3);
    }
    smpEvents();
    recovery();
#else
    assert(!mailbox[16] && gQmp.state == QcomQmpOpen);
    reset();
    assert(attachIrqs() && !vote(5, 6));
#endif
}
