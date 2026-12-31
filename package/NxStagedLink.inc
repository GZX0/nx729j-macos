// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J only. The ADSP worker owns the wire. An explicit requester can
// release one stage or queue one connector read, never poll GLINK itself.
namespace {
enum NxLinkState : unsigned { NxWaiting, NxAvailable, NxActive, NxComplete, NxFailed };
static unsigned nxGlinkState, nxUcsiState;
static uint32_t nxExpectedPort; // protected by nxBatteryLock
static unsigned nxLinkRead(const unsigned &word) {
    return __atomic_load_n(&word, __ATOMIC_ACQUIRE);
}
static void nxLinkSet(unsigned &word, NxLinkState next) {
    __atomic_store_n(&word, unsigned(next), __ATOMIC_RELEASE);
}
static bool nxLinkLive() {
    return nxStagedBoot() && nxWatchdog.allowClients() && !nxBlocked() &&
           nxAuditAwake() && nx_touch_supply_ready();
}
// The worker is the only writer of the negotiated session and SMP2P state.
// No sysctl caller may race a read of those fields with a receive callback.
static bool nxStagedPeer() {
    return native_adsp_stats[0] >= StReady && nxWatchdogOK() && nxLinkLive() &&
           !nxSmp2pPaused && (gSlave & (kReady | kFatal)) == kReady;
}
static void nxStagedAbort() {
    nxStagedResult(false);
    nxLinkSet(nxGlinkState, NxFailed);
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (lock) IOLockLock(lock);
    nxLinkSet(nxUcsiState, NxFailed);
    nxPortPending = false;
    nxPortUnsent = false;
    nxPanPending = false;
    if (lock) IOLockUnlock(lock);
}
// Called under nxBatteryLock after nxPortService. Readiness includes a
// real PMIC/charger_pd round or the existing verified connector-only
// fallback. A GLINK version agreement alone cannot authorize a query.
static bool nxCanReadPort(uint64_t now) {
    return nxPortView.phase != nx_ucsi::View::Offline &&
           nxPortView.phase != nx_ucsi::View::Failed &&
           nxPanView.state != NxPan::Failed &&
           nxPortView.generation != UINT32_MAX && !nxManualBusy(true) && nxConnectorWindow(now);
}
// Under nxBatteryLock. The sysctl side only reads published state. A
// pending property GET can itself move Available to Waiting before the
// worker runs. Only that worker may inspect the negotiated peer directly.
static bool nxStagedPmicReady(bool dequeue) {
    if (!nxLinkLive() || nxLinkRead(nxGlinkState)!=NxComplete || nxPortDiagnostic ||
        nxPortPending || nxPortUnsent || nxPortView.error || nxPanView.state==NxPan::Failed ||
        nxPanView.waiting || nxPanView.notices!=nxPanView.confirmed ||
        nxBatteryReading.phase!=nx_battery::Sample::Complete) return false;
    if (dequeue && (!gGlink.version_agreed || gGlink.broken || nxSmp2pPaused ||
                    (gSlave & (kReady | kFatal))!=kReady)) return false;
    const auto gate=nxLinkRead(nxUcsiState);
    if (!nxPortView.generation)
        return nxPortView.phase==nx_ucsi::View::Idle && (gate==NxAvailable || (dequeue && gate==NxWaiting));
    // A timeout or a withdrawn transaction must not authorize more
    // traffic via a different interface. A stale role is never used.
    return gate==NxComplete && nxPortView.generation==nxExpectedPort &&
           (nxPortView.phase==nx_ucsi::View::Ready || nxPortView.phase==nx_ucsi::View::Expired);
}
// Port 0 notifications are a separate, opt-in PMIC owner. A completed
// UCSI generation establishes a working transport, never an enduring
// role. Each accepted event still invalidates the old connection.
static bool nxStagedPanReady(bool dequeue) {
    return nxLinkRead(nxUcsiState)==NxComplete && nxExpectedPort &&
           nxPortView.generation==nxExpectedPort && nxAltReading.listening &&
           nxPanView.state==NxPan::Off && nxBatteryReading.publishable() &&
           nxStagedPmicReady(dequeue);
}
// Worker only, under nxBatteryLock, before handing any request to
// Session::connector. The old carrier has already been withdrawn by
// the receive callback. Restore only the previous completed transaction
// number. No role survives, and no manual request can pass the ACK debt.
static bool nxStagedYieldToPan(const NxPan::View &pan) {
    if ((nxPortPending!=1 && nxPortPending!=nx_ucsi::Query::registerRequest) ||
        nxPortDiagnostic || nxLinkRead(nxUcsiState)!=NxActive ||
        nxLinkRead(nxGlinkState)!=NxComplete || !nxLinkLive() || !gGlink.version_agreed ||
        gGlink.broken || nxSmp2pPaused || (gSlave & (kReady | kFatal))!=kReady ||
        !nxExpectedPort || !nxPortView.generation || nxPortView.generation!=nxExpectedPort-1 ||
        nxPortView.error || (nxPortView.phase!=nx_ucsi::View::Ready &&
                             nxPortView.phase!=nx_ucsi::View::Expired) ||
        nxPanView.state!=NxPan::Listening || pan.state!=NxPan::Listening ||
        pan.error || pan.notices<=nxPanView.notices || pan.notices<=pan.confirmed) return false;
    nxPortView.phase=nx_ucsi::View::Expired;
    nxPortView.status=0;
    nxPortView.contract={};
    nxExpectedPort=nxPortView.generation;
    nxLinkSet(nxUcsiState,NxComplete);
    return true;
}
static void nxStagedProgress(uint64_t now) {
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    const auto state = nxLinkRead(nxUcsiState);
    if (state == NxActive) {
        if (!nxPortPending && nxPortView.phase != nx_ucsi::View::Running) {
            const bool valid = nxPortView.generation == nxExpectedPort && nxPortView.fresh(now);
            // A stalled local queue must not require reboot. Only re-arm
            // when the worker proves it never submitted the request and
            // the original generation is unchanged. No automatic replay.
            // A wire timeout, unconsumed ACK or changed owner is terminal.
            const bool unsent = nxPortUnsent && nxExpectedPort && !nxPortView.error &&
                nxPortView.generation == nxExpectedPort - 1 &&
                (nxPortView.phase == nx_ucsi::View::Idle || nxPortView.phase == nx_ucsi::View::Expired) &&
                now >= nxPortRequestedAt && now - nxPortRequestedAt >= 1000 &&
                nxLinkRead(nxGlinkState)==NxComplete && gGlink.version_agreed && !gGlink.broken &&
                nxLinkLive() && !nxSmp2pPaused && (gSlave & (kReady | kFatal)) == kReady &&
                nxCanReadPort(now);
            nxLinkSet(nxUcsiState, nxPortUnsent ? (unsent ? NxAvailable : NxFailed)
                                                : (valid ? NxComplete : NxFailed));
            nxPortUnsent = false;
        }
    } else if (state == NxWaiting || state == NxAvailable) {
        const bool ready = gGlink.version_agreed && nxCanReadPort(now);
        if (ready) nxLinkSet(nxGlinkState, NxComplete);
        nxLinkSet(nxUcsiState, ready ? NxAvailable : NxWaiting);
    }
    IOLockUnlock(lock);
}
static void nxStagedWorker() {
    if (!nxStagedPeer()) {fail(StReady, -EIO); return;}
    nxStagedResult(true);
    nxLinkSet(nxGlinkState, NxAvailable);
    // Process handover, fatal and watchdog interrupts while waiting.
    // Do not allocate any FIFO or open a channel on an early doorbell.
    while (nxLinkRead(nxGlinkState) == NxAvailable) {
        service(waitEvents(1000));
        if (!nxStagedPeer()) {
            if (native_adsp_stats[0] >= 0) fail(StReady, -EIO);
            return;
        }
    }
    if (nxLinkRead(nxGlinkState) != NxActive) return;
    serviceSmp2p();
    if (!nxStagedPeer()) {
        if (native_adsp_stats[0] >= 0) fail(StReady, -EIO);
        return;
    }
    const uint64_t began = nxBatteryClock();
    if (!startGlink()) return;
    for (;;) {
        if (!nxStagedPeer() || gGlink.broken || !gNxBattery.pollMs()) {
            if (native_adsp_stats[0] >= 0) fail(StGlink, -EIO);
            return;
        }
        const uint64_t now = nxBatteryClock();
        // Leave time for service discovery, all six property reads and
        // one refresh after a cable change. No automatic second attempt.
        if (nxLinkRead(nxGlinkState) == NxActive &&
            (now < began || now - began >= 40000)) {fail(StGlink, -ETIMEDOUT); return;}
        nxStagedProgress(now);
        service(waitEvents(gNxBattery.pollMs()) | kEvSend);
    }
}
} // namespace

extern "C" int nx_glink_start(int request) {
    if (!request) return int(nxLinkRead(nxGlinkState));
    if (request != 1) return -EINVAL;
    if (!nxLinkLive()) return -ENOTSUP;
    unsigned expected = NxAvailable;
    if (!__atomic_compare_exchange_n(&nxGlinkState, &expected, unsigned(NxActive), false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return expected == NxWaiting ? -EAGAIN : -EALREADY;
    wake(kEvSend);
    return 0;
}
extern "C" int nx_ucsi_start(int request) {
    if (!request) return int(nxLinkRead(nxUcsiState));
    const bool notify = request == int(nx_ucsi::Query::notifyRequest);
    const bool registration = request == int(nx_ucsi::Query::registerRequest);
    if (request != 1 && !notify && !registration) return -EINVAL;
    if (!nxLinkLive()) return -ENOTSUP;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return -EAGAIN;
    IOLockLock(lock);
    const auto state = nxLinkRead(nxUcsiState);
    const auto now = nxBatteryClock();
    int rc = 0;
    if (state == NxFailed) rc = -EIO;
    else if (state == NxActive) rc = -EBUSY;
    else if (nxLinkRead(nxGlinkState) != NxComplete ||
             (state != NxAvailable && state != NxComplete) || !nxCanReadPort(now)) rc = -EAGAIN;
    else if (notify && (state != NxAvailable || nxPortDiagnostic || nxPortView.generation ||
                        nxPortView.phase != nx_ucsi::View::Idle || nxPortView.version ||
                        nxPortView.error || !nxPortWindow(now))) rc = -ENOTSUP;
    else if (registration && (state!=NxComplete || !nxPortView.events.basic ||
        nxPortView.events.enabled || !nxPortView.generation || !nxStagedPmicReady(false) ||
        nxPanView.state!=NxPan::Listening || !nxBatteryReading.publishable() ||
        !nxAltReading.listening || nxPortWindow(now)<1500)) rc=-ENOTSUP;
    else {
        // Matching the next generation prevents reuse of a prior status
        // when a queued command is withdrawn before it goes on the wire.
        nxExpectedPort = nxPortView.generation + 1;
        nxPortRequestedAt = now;
        nxPortUnsent = false;
        nxPortPending = unsigned(request);
        nxLinkSet(nxUcsiState, NxActive);
    }
    IOLockUnlock(lock);
    if (!rc) wake(kEvSend);
    return rc;
}
