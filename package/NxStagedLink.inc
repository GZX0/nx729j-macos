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
    nxHidWatch.lose(nx_hid_watch::Link);
    if (nxHidQueued) nxInputPending=false;
    nxHidQueued=false;
    nxPortPending = false;
    nxPortUnsent = false;
    nxPanPending = false;
    nxDomainPending=0;
    nxDomainView.invalidate();
    nxSensorsPending=false;
    nxSensorsView={};
    nxTrialWithdraw();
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
// Under nxBatteryLock. A live xHC session does not own GLINK. The only
// extra packets are the ordinary connector GET/ACK, the two measured
// USBIN properties and the existing six-property battery sequence.
static bool nxHidPeer() {
    const auto gate=nxLinkRead(nxUcsiState);
    return nxLinkLive() && nxLinkRead(nxGlinkState)==NxComplete && !nxPortDiagnostic &&
        !nxPortUnsent && (gate==NxComplete ||
            (gate==NxActive && nxHidWatch.phase==nx_hid_watch::PortWait)) &&
        !nxPowerPending && !nxPanPending && !nxSensorsPending && !nxTrialPending &&
        !nxDomainPending && !nxDomainView.running() &&
        !nxTrialView.running() && nxSensorsView.phase!=NxSensors::Running &&
        nxPowerView.phase!=NxPower::View::Running;
}
static bool nxHidWorkerPeer() {
    return nxHidPeer() && gGlink.version_agreed && !gGlink.broken && !nxSmp2pPaused &&
           (gSlave & (kReady|kFatal))==kReady;
}
static void nxHidDequeue(uint64_t now) {
    nxHidQueued=false;
    const bool valid=nxHidWatch.check(nxPortView,nxInputView,nxBatteryReading,
        nxAltReading,nxPanView,now,nxHidWorkerPeer());
    if (valid && !nxHidWatch.ending) {
        // An acknowledged IRQ can race a queued renewal before it ever
        // leaves this worker. Undo only that local queue transition. A
        // completed GET is kept for its matching USBIN, never sent again.
        // Test the unpublished pair on a copy so a concurrent display
        // check cannot see the new edge with the previous PAN/GET views.
        if (nxHidWatch.displayProof && nx_hid_watch::isDisplay(nxHidWatch.mode) &&
            !nxHidWatch.pulseAt && gNxBattery.panView().notices!=nxPanView.notices) {
            auto trial=nxHidWatch;
            if (trial.check(nxPortView,nxInputView,nxBatteryReading,gNxBattery.altMode(),
                            gNxBattery.panView(),now,nxHidWorkerPeer()) && trial.pulseAt) {
                const auto gate=nxLinkRead(nxUcsiState);
                if (nxPortPending==1 && !nxInputPending && gate==NxActive &&
                    nxHidWatch.phase==nx_hid_watch::PortWait && nxExpectedPort &&
                    nxExpectedPort-1==nxPortView.generation &&
                    nxPortView.generation==nxHidWatch.port.generation) {
                    nxPortPending=0;
                    nxExpectedPort=nxPortView.generation;
                    nxLinkSet(nxUcsiState,NxComplete);
                    nxHidWatch.phase=nx_hid_watch::Live;
                } else if (nxInputPending && !nxPortPending && gate==NxComplete &&
                           nxHidWatch.phase==nx_hid_watch::InputWait &&
                           nxExpectedPort==nxPortView.generation &&
                           nxPortView.generation==nxHidWatch.port.generation+1 &&
                           nxInputView.generation==nxHidWatch.input.generation) {
                    nxInputPending=false;
                    nxHidWatch.phase=nx_hid_watch::PortWait;
                }
            }
        }
        return;
    }
    // No command was submitted. Restore only the preceding generation
    // and do not touch any independently outstanding wire transaction.
    if (nxPortPending==1 && nxLinkRead(nxUcsiState)==NxActive &&
        nxExpectedPort && nxExpectedPort-1==nxPortView.generation) {
        nxPortPending=0;
        nxExpectedPort=nxPortView.generation;
        nxLinkSet(nxUcsiState,NxComplete);
    }
    nxInputPending=false;
}
static bool nxHidService(uint64_t now) {
    if (!nxHidWatch.running()) return false;
    const bool idle=!nxManualBusy(true) && nxLinkRead(nxUcsiState)==NxComplete;
    const auto action=nxHidWatch.step(nxPortView,nxInputView,nxBatteryReading,
        nxAltReading,nxPanView,now,nxHidWorkerPeer(),idle);
    // Only the GLINK thread updates this short-lived receive hint. An IRQ
    // must still pass the connector, acknowledgement and DPCD checks.
    gNxBattery.stream(nxHidWatch.running() && !nxHidWatch.ending && nxHidWatch.displayProof &&
        nx_hid_watch::isDisplay(nxHidWatch.mode)?nxHidWatch.observed().events:0,now);
    if (action==nx_hid_watch::Nothing) return false;
    if (action==nx_hid_watch::Refresh)
        return gNxBattery.prepareRefresh() || nxHidWatch.lose(nx_hid_watch::Link);
    if (!nxStagedPmicReady(true) || nxExpectedPort!=nxPortView.generation)
        return nxHidWatch.lose(nx_hid_watch::Link);
    if (action==nx_hid_watch::GetPort) {
        if (!nxCanReadPort(now)) return nxHidWatch.lose(nx_hid_watch::Aged);
        nxExpectedPort=nxPortView.generation+1;
        nxPortPending=1;
        nxLinkSet(nxUcsiState,NxActive);
    } else if (action==nx_hid_watch::GetInput) {
        if (nxInputView.phase==NxInputView::Failed || nxInputView.phase==NxInputView::Offline)
            return nxHidWatch.lose(nx_hid_watch::Pair);
        nxInputPending=true;
    } else return nxHidWatch.lose(nx_hid_watch::Link);
    nxPortRequestedAt=now;
    nxHidQueued=true;
    return true;
}
// A monitor can raise HPD between GET and ACK. A fully drained ordinary
// transaction on the same lanes can return to the GET-only gate. It
// cannot become a usable result. Wait for the independent PAN ACK, and
// never retry the command on behalf of the caller.
static bool nxRetiredHotplug(uint64_t now) {
    const auto &pan=nxPanView;
    const auto &a=nxAltReading;
    return !nxPortUnsent && !nxPortDiagnostic && nxPortView.generation==nxExpectedPort &&
        !nxHidQueued && nxHidWatch.phase==nx_hid_watch::Off &&
        now>=nxPortRequestedAt && now-nxPortRequestedAt<1000+nx_ucsi::Query::budgetMs &&
        a.fresh(now) && a.received>=nxPortRequestedAt && a.svid==0xff01 &&
        !a.irq && !a.irqSince && !a.irqChain && a.orientation<2 && a.hpd<=1 &&
        ((a.pin==3 && a.mux==2) || (a.pin==4 && a.mux==3)) &&
        pan.state==NxPan::Listening && !pan.error && pan.notices==a.events &&
        (pan.confirmed==pan.notices || (pan.notices && pan.confirmed==pan.notices-1)) &&
        nxPortView.drained(a.events) && nxBatteryReading.publishable() &&
        nxBatteryReading.phase==nx_battery::Sample::Complete && nxBatteryReading.usb==1 &&
        nxLinkRead(nxGlinkState)==NxComplete && gGlink.version_agreed && !gGlink.broken &&
        native_adsp_stats[0]>=StReady && nxLinkLive() && !nxSmp2pPaused &&
        (gSlave & (kReady|kFatal))==kReady;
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
            const bool retired=!valid && nxRetiredHotplug(now);
            nxLinkSet(nxUcsiState, nxPortUnsent ? (unsent ? NxAvailable : NxFailed) :
                      valid ? NxComplete : retired ? (nxCanReadPort(now) ? NxAvailable : NxWaiting) : NxFailed);
            nxPortUnsent = false;
        }
    } else if (state == NxWaiting || state == NxAvailable) {
        const bool ready = gGlink.version_agreed && nxCanReadPort(now);
        if (ready) nxLinkSet(nxGlinkState, NxComplete);
        nxLinkSet(nxUcsiState, ready ? NxAvailable : NxWaiting);
    }
    const bool again=nxHidWatch.running() && nxHidService(nxBatteryClock());
    IOLockUnlock(lock);
    if (again) wake(kEvSend);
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

// The opt-in is bound to *both* measured serials. Merely arming it
// does not open the controller, claim the bus or start PMIC polling.
extern "C" int nx_hid_watch_submit(unsigned gen) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock) return -ENOTSUP;
    IOLockLock(lock);
    int rc=0;
    if (!gen) {
        if (nxHidWatch.running() && (nx_hid_watch::isDisplay(nxHidWatch.mode) ||
            nxHidWatch.mode==nx_hid_watch::Peripheral)) rc=-EBUSY;
        else if (nxHidWatch.running()) nxHidWatch.ending=true;
        else if (nxHidWatch.phase==nx_hid_watch::Armed) nxHidWatch={};
        else rc=-EALREADY;
    } else if (gen<2) rc=-EINVAL;
    else if (nxHidWatch.running() || nxManualBusy(true)) rc=-EBUSY;
    else if (!nxStagedPmicReady(false) || nxHidQueued ||
        !nxHidWatch.arm(gen,nxPortView,nxInputView,nxBatteryReading,
                        nxAltReading,nxPanView,nxBatteryClock())) rc=-EAGAIN;
    IOLockUnlock(lock);
    return rc;
}
static bool nxStartDesktop(unsigned gen,unsigned pair,bool input,bool install=true);
// Validate a native request before the board starts. A copy tests the
// arm, pair and connector evidence without consuming the real watch.
extern "C" bool nx_native_watch_ready(unsigned gen,unsigned pair,unsigned mode) {
    using namespace nx_hid_watch;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    // Desktop input has its own combined watch. Test an uninstalled
    // candidate under the same lock, never pre-arm the HID-only path.
    if (mode==DesktopHid) return nxStartDesktop(gen,pair,true,false);
    if (!lock || gen<3 || !pair || (mode!=Dock && mode!=Quiet && mode!=Screen)) return false;
    IOLockLock(lock);
    Watch check=nxHidWatch;
    const bool ok=!nxHidQueued && !nxManualBusy(true) && nxStagedPmicReady(false) &&
        check.begin(gen,pair,mode,nxPortView,nxInputView,nxBatteryReading,
                    nxAltReading,nxPanView,nxBatteryClock());
    IOLockUnlock(lock);
    return ok;
}
// Called after the board worker configures an input or validates an
// empty, externally powered hub socket. No opt-in leaves the short test intact.
extern "C" bool nx_hid_watch_begin(unsigned gen,unsigned pair,unsigned mode) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || nx_hid_watch::isDisplay(mode) || mode==nx_hid_watch::Peripheral) return false;
    IOLockLock(lock);
    const bool ok=!nxHidQueued && !nxManualBusy(true) && nxStagedPmicReady(false) &&
        nxHidWatch.begin(gen,pair,mode,nxPortView,nxInputView,nxBatteryReading,
                         nxAltReading,nxPanView,nxBatteryClock());
    IOLockUnlock(lock);
    if (ok) wake(kEvSend);
    return ok;
}
// Called only by the parked xHC worker. A new manual start can replace a
// finished USB2-only lease. The old watch is never edited on rejection.
// An interrupted configuration also needs independent hardware CSC and
// a new, acknowledged UCSI change. Never use a display/SS/peripheral lease.
extern "C" bool nx_hid_replug_arm(unsigned prior,unsigned mode,unsigned gen,unsigned pair,
                                  bool changed,bool install) {
    using namespace nx_hid_watch;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || prior<2 || gen<=prior || !pair ||
        (mode!=Dock && mode!=Source && mode!=Quiet && mode!=Screen)) return false;
    IOLockLock(lock);
    const Watch &old=nxHidWatch;
    const auto &events=nxPortView.events;
    const bool finished=old.phase==Closed && (old.reason==Cancel || old.reason==Idle);
    const bool pulled=(old.phase==Lost && (old.reason==Change || old.reason==Event ||
        old.reason==Supply)) || (old.phase==Closed && old.reason==Host);
    const bool unused=old.phase==Off && !old.root && !changed;
    const bool retired=old.root==prior && old.mode==mode && !old.paired &&
        gen>old.port.generation && pair>old.input.generation && old.port.events.capGen==events.capGen &&
        events.confirmed>=old.port.events.confirmed &&
        (changed ? pulled && events.confirmed>old.port.events.confirmed &&
                   events.lastGen>=old.port.generation && events.lastGen<gen : finished);
    Watch candidate{};
    const bool ok=(unused || retired) && nxStagedBoot() && !nxHidQueued && !nxManualBusy(true) &&
        !nxTrialView.uncertain && nxHidPeer() && nxStagedPmicReady(false) &&
        !nxInputView.voltageFault && nxPortView.version==0x110 &&
        candidate.arm(gen,nxPortView,nxInputView,nxBatteryReading,nxAltReading,nxPanView,nxBatteryClock()) &&
        candidate.first==pair && candidate.mode==mode && !candidate.usbMux();
    if (ok && install) nxHidWatch=candidate;
    IOLockUnlock(lock);
    return ok;
}
// A peripheral session cannot be acquired through the keyboard controls.
// Pair lookup is passive. The owner has to present that same pair again
// after checking the board, without holding any MMIO or SMMU lock.
static unsigned nxComputerWatch(unsigned gen,unsigned pair) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || gen<3) return 0;
    IOLockLock(lock);
    nx_hid_watch::Watch candidate{};
    const auto at=nxBatteryClock();
    const bool valid=nxStagedBoot() && nxHidWatch.phase==nx_hid_watch::Off &&
        !nxHidQueued && !nxManualBusy(true) && !nxTrialView.uncertain && !nxSensorsView.live(at) &&
        nxStagedPmicReady(false) && nxHidPeer() &&
        candidate.arm(gen,nxPortView,nxInputView,nxBatteryReading,nxAltReading,nxPanView,at,false,false,true) &&
        (!pair || candidate.begin(gen,pair,nx_hid_watch::Peripheral,nxPortView,nxInputView,nxBatteryReading,
                                  nxAltReading,nxPanView,at));
    if (valid && pair) nxHidWatch=candidate;
    IOLockUnlock(lock);
    if (valid && pair) wake(kEvSend);
    return valid?candidate.first:0;
}
extern "C" unsigned nx_pc_input(unsigned gen) {return nxComputerWatch(gen,0);}
extern "C" bool nx_pc_begin(unsigned gen,unsigned pair) {return pair && nxComputerWatch(gen,pair)==pair;}
extern "C" int nx_pc_stop(unsigned gen) {
    if (gen<3) return -EINVAL;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock) return -ENOTSUP;
    IOLockLock(lock);
    const bool ok=nxHidWatch.running() && nxHidWatch.mode==nx_hid_watch::Peripheral &&
        !nxHidWatch.ending && nxHidWatch.root==gen;
    if (ok) nxHidWatch.ending=true;
    IOLockUnlock(lock);
    return ok?0:-EALREADY;
}
// No manual HID opt-in can start a desktop. The only caller holds the
// active scanout grant and has already checked the DPU and both CC samples.
static bool nxStartDesktop(unsigned gen,unsigned pair,bool input,bool install) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || gen<3 || !pair) return false;
    IOLockLock(lock);
    nx_hid_watch::Watch candidate{};
    const auto at=nxBatteryClock();
    const bool ok=nxHidWatch.phase==nx_hid_watch::Off && !nxHidQueued && !nxManualBusy(true) &&
        nxStagedPmicReady(false) && nxHidPeer() &&
        candidate.arm(gen,nxPortView,nxInputView,nxBatteryReading,nxAltReading,nxPanView,at,true,input) &&
        candidate.begin(gen,pair,input?nx_hid_watch::DesktopHid:nx_hid_watch::Desktop,nxPortView,nxInputView,nxBatteryReading,
                        nxAltReading,nxPanView,at);
    if (ok && install) nxHidWatch=candidate;
    IOLockUnlock(lock);
    if (ok && install) wake(kEvSend);
    return ok;
}
extern "C" bool nx_desktop_begin(unsigned gen,unsigned pair) {return nxStartDesktop(gen,pair,false);}
extern "C" bool nx_desktop_hid_begin(unsigned gen,unsigned pair) {return nxStartDesktop(gen,pair,true);}
// Poll on the display worker. 0 revoked, 1 steady, 2 waiting for the
// owner's PAN_ACK, 3 requiring a new link check before the next flip.
extern "C" int nx_desktop_attention(unsigned gen,unsigned *serial) {
    if (!serial) return 0;
    *serial=0;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !gen) return 0;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    int state=0;
    if (nxHidWatch.root==gen && nx_hid_watch::isDisplay(nxHidWatch.mode) &&
        nxHidWatch.check(nxPortView,nxInputView,nxBatteryReading,nxAltReading,nxPanView,now,nxHidPeer())) {
        *serial=nxHidWatch.observed().events;
        state=nxHidWatch.awaitingAck ? 2 : nxHidWatch.pulseAt ? 3 : 1;
    }
    IOLockUnlock(lock);
    return state;
}
// Only the worker that has just checked DEVICE_SERVICE_IRQ_VECTOR, the
// receiver count (for a converter) and DPCD lane status may call this.
extern "C" bool nx_desktop_proof(unsigned gen,unsigned serial) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !gen || !serial) return false;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const bool ok=nxHidWatch.root==gen && nx_hid_watch::isDisplay(nxHidWatch.mode) &&
        nxHidWatch.check(nxPortView,nxInputView,nxBatteryReading,nxAltReading,nxPanView,now,nxHidPeer()) &&
        !nxHidWatch.awaitingAck && serial==nxHidWatch.observed().events;
    const bool resume=ok && nxHidWatch.pulseAt;
    if (ok) {
        nxHidWatch.displayProof=now;
        nxHidWatch.pulseAt=0;
    }
    IOLockUnlock(lock);
    if (resume) wake(kEvSend);
    return ok;
}
// A late cancellation must not touch a different worker, including a
// keyboard session. The display retains its mappings during cleanup.
extern "C" int nx_desk_stop_submit(unsigned gen) {
    if (gen<3) return -EINVAL;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock) return -ENOTSUP;
    IOLockLock(lock);
    const bool ok=nxHidWatch.running() && nx_hid_watch::isDisplay(nxHidWatch.mode) &&
        !nxHidWatch.ending && nxHidWatch.root==gen;
    if (ok) nxHidWatch.ending=true;
    IOLockUnlock(lock);
    return ok?0:-EALREADY;
}
// 1 active, 2 orderly cancellation requested, 0 authorization lost.
// No MMIO, GLINK, sysctl or notification calls under the shared lock.
extern "C" int nx_hid_watch_live(unsigned gen) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !gen) return 0;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const bool ok=nxHidWatch.root==gen && nxHidWatch.check(nxPortView,nxInputView,
        nxBatteryReading,nxAltReading,nxPanView,now,nxHidPeer());
    if (ok) nxHidWatch.client=now;
    const int result=ok ? (nxHidWatch.ending?2:1) : 0;
    IOLockUnlock(lock);
    return result;
}
extern "C" void nx_hid_watch_end(unsigned gen,bool clean,unsigned reason) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    if (nxHidWatch.root==gen && (nxHidWatch.running() || nxHidWatch.phase==nx_hid_watch::Armed)) {
        nxHidWatch.phase=nx_hid_watch::Closed;
        const bool known=reason==nx_hid_watch::Cancel || reason==nx_hid_watch::Idle ||
            reason==nx_hid_watch::Heat || reason==nx_hid_watch::Sensor;
        nxHidWatch.reason=clean && known ? nx_hid_watch::Reason(reason) : nx_hid_watch::Host;
    }
    IOLockUnlock(lock);
}
extern "C" void nx_hid_watch_report(unsigned gen,unsigned attached,unsigned keys,unsigned mouse) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    if (gen==nxHidWatch.root && nxHidWatch.running()) {
        nxHidWatch.attached=attached;
        nxHidWatch.keys=keys;
        nxHidWatch.mouse=mouse;
    }
    IOLockUnlock(lock);
}
extern "C" int nx_hid_watch_text(char *out,size_t n) {
    if (!out || !n) return 0;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock) return snprintf(out,n,"watch=off");
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const auto w=nxHidWatch;
    IOLockUnlock(lock);
    if (w.phase==nx_hid_watch::Off) return snprintf(out,n,"watch=off");
    const bool expired=(w.phase==nx_hid_watch::Armed && (now<w.since || now-w.since>=w.armMs)) ||
        (w.running() && (now<w.last || now-w.client>=w.clientBeat || now-w.worker>=w.beat ||
                         !w.port.fresh(now) || !w.input.fresh(now)));
    return snprintf(out,n,"watch=%s root=%u input=%u mode=%u port=%u pair=%u rounds=%u stop=%u reason=%u "
        "inputs=%u kbd_reports=%u mouse_reports=%u",
        expired?"expired":w.name(),w.root,w.first,w.mode,w.port.generation,w.input.generation,
        w.rounds,unsigned(w.ending),unsigned(w.reason),w.attached,w.keys,w.mouse);
}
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
    if (nxHidWatch.running()) rc = -EBUSY;
    else if (state == NxFailed) rc = -EIO;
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
