// SPDX-License-Identifier: BSD-2-Clause-Patent
// Feed the board IRQ, RPMh and load_state code simulated MMIO and deadlines.
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "NxAdspLayout.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "NxSurveyConstants.inc"

constexpr unsigned irqEnable = 0xd00 / 4, irqStatus = 0xd04 / 4, irqClear = 0xd08 / 4;
constexpr unsigned control = 0xfc4 / 4, status = 0xfc8 / 4, enable = 0xfcc / 4;
constexpr unsigned cmd0 = 0xfe0 / 4, cmd1 = 0xff8 / 4, complete = 1u << 16;
struct Window {} gRsc, gIpcc;
uint32_t rsc[0x1000 / 4], mailbox[0x400 / 4];
QcomRscLayout gLayout;
QcomQmp gQmp;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone;
int32_t native_adsp_stats[16];
unsigned writes, clears, enables, ipccError, rscError, attaches, kicks, waits;
bool ack;
uint64_t now;
enum Result { Success, LostIrq, Busy, Incomplete0, Incomplete1, Delayed } result;

uint32_t rd(const Window &w, uint64_t at) {
    assert(&w == &gRsc && !(at & 3) && at < sizeof rsc);
    return rsc[at / 4];
}
void wr(const Window &w, uint64_t at, uint32_t value) {
    if (&w == &gIpcc) {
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
void ipccIrq(void *) { abort(); }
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
    gIrq = ack = false;
    result = Success;
    armcpu_spi_attach = attach;
    rsc[0] = 0x30000;
    rsc[irqEnable] = 4;
    rsc[irqStatus] = rsc[status] = 1;
    gLayout = qcom_rsc_layout(rsc[0]);
#if NX729J_ADSP
    nxVoteInFlight = false;
#else
    gTcs = -1;
#endif
    qcom_qmp_init(&gQmp, mailbox, sizeof mailbox, [](void *) { ++kicks; }, nullptr);
    gQmp.box = 0x40;
    gQmp.state = QcomQmpOpen;
}
int main() {
    reset();
    ack = true;
    assert(sendLoadState() == 0 && gQmp.state == QcomQmpOpen && kicks == 1 && waits == 1);
    reset();
    assert(sendLoadState() == -60 && kicks == 1 && waits == 1);
#if NX729J_ADSP
    assert(mailbox[16] == QCOM_QMP_MESSAGE && gQmp.state == QcomQmpSending);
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
    ipccError = 31;
    assert(!attachIrqs() && !enables && !gIrq && attaches == 1 && native_adsp_stats[1] == 31);
    reset();
    rscError = 32;
    assert(!attachIrqs() && !enables && !gIrq && attaches == 2 && native_adsp_stats[1] == 32);
    assert(vote(5, 6) == -16 && !writes);
    for (unsigned i = 0; i < 4; ++i) {
        reset();
        if (i == 0) rsc[0] = 0x40000;
        if (i == 1) rsc[enable] = 8;
        if (i == 2) rsc[irqStatus] |= 2;
        if (i == 3) rsc[status] = 0;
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
#else
    assert(!mailbox[16] && gQmp.state == QcomQmpOpen);
    reset();
    assert(attachIrqs() && !vote(5, 6));
#endif
}
