// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in AdspProbe.cpp in the NX729J branch. Sysctl callers can only
// enqueue a single query. All GLINK calls stay on the existing ADSP worker.
#include "NxQmp.h"
#include "NxDisplayUsb.h"
#include "NxOtgSense.h"
#include "NxSensorRequest.h"
static nx_ucsi::View nxPortView{};
// One locked slot. Clearing a request always clears its mode as well.
static unsigned nxPortPending; // 0 empty, 1 GET, 5 basic handshake, 6 connector registration
#if defined(NX729J_ADSP) && NX729J_ADSP
// Protected by nxBatteryLock. Evidence that an explicit connector request
// expired in our own queue before handing it to the GLINK query machine.
// Do not infer this from an idle transport or the absence of a response.
static bool nxPortUnsent;
#include "NxHidWatch.h"
static nx_hid_watch::Watch nxHidWatch{};
static bool nxHidQueued;
namespace {
static bool nxStagedPmicReady(bool dequeue);
static void nxHidDequeue(uint64_t now);
static bool nxStagedPanReady(bool dequeue);
static bool nxStagedYieldToPan(const nx_alt::Subscription::View &pan);
}
#endif
// A short worker heartbeat after a first-round battery timeout permits
// an explicit UCSI query only. Never infer a role for the PHY from it.
static bool nxPortDiagnostic;
static uint64_t nxPortVerifiedAt;
using NxInputView = nx_battery::UsbInput::View;
static NxInputView nxInputView{};
static bool nxInputPending;
using NxPower = nx_battery::PowerSensors;
static NxPower::View nxPowerView{};
static nx_battery::CycleCache nxCycles{};
static unsigned nxPowerPending;
using NxPan = nx_alt::Subscription;
static NxPan::View nxPanView{};
static nx_battery::PanCause nxPanCause{};
static bool nxPanPending;
static unsigned nxPanRefresh;
static nx_display_usb::Resubscribe nxPanPairs{};
using NxSensors = nx_qsh::Survey;
static NxSensors::View nxSensorsView{};
static bool nxSensorsPending;
using NxDomains=nx_qsh::DomainCheck;
static NxDomains::View nxDomainView{};
static unsigned nxDomainPending;
#if defined(NX729J_ADSP) && NX729J_ADSP
// Under nxBatteryLock. A completed UCSI exchange checks the transport,
// never the existence of SSC or an audio endpoint. A live display event,
// an HID session or an uncertain PMIC owner takes priority over discovery.
static bool nxDomainReady(bool worker) {
    const auto &e=nxPortView.events;
    return !nxHidWatch.running() && nxHidWatch.phase!=nx_hid_watch::Armed &&
        !nxHidQueued && nxStagedPmicReady(worker) && nxPortView.generation &&
        nxPortView.version==0x110 && e.basic && e.enabled && e.connectors==1 &&
        e.capGen && e.capGen<=nxPortView.generation && e.indications==e.confirmed &&
        nxAltReading.listening && nxPanView.state==NxPan::Listening && !nxPanView.error &&
        nxBatteryReading.publishable() && nxBatteryReading.deciC>=50 &&
        nxBatteryReading.deciC<=420 && nxBatteryReading.percent>=20;
}
#endif
using NxTrial = nx_qsh::Burst;
static_assert(NxSensors::rounds==16 && nx_qsh::Count==6,"check guarded sensor request layout");
static NxTrial::View nxTrialView{};
static unsigned nxTrialPending;
// Called with nxBatteryLock held. Preserve evidence of a possibly live
// remote stream even when the ADSP watchdog stops the owner altogether.
static void nxTrialWithdraw() {
    nxTrialPending = 0;
    if (nxTrialView.phase == NxTrial::Off) return;
    const auto old = nxTrialView;
    nxTrialView = {};
    nxTrialView.phase = NxTrial::Failed;
    nxTrialView.kind = old.kind;
    nxTrialView.attempted = old.attempted;
    nxTrialView.error = old.error ? old.error : NxTrial::Offline;
    nxTrialView.stopped = old.stopped;
    nxTrialView.closed = old.closed;
    nxTrialView.uncertain = old.uncertain || (old.running() && !old.stopped);
}
static_assert(nx_battery::UsbInput::budgetMs == nx_ucsi::Query::budgetMs,
              "manual requests share the same scheduling window");
static_assert(NxPower::budgetMs == nx_ucsi::Query::budgetMs && NxPower::UsbType == 8,
              "power sensor requests share the same window and fixed ID range");
static_assert(NxSensors::budgetMs == nx_ucsi::Query::budgetMs,
              "sensor discovery must finish before the next PMIC refresh");
static uint64_t nxPortRequestedAt;
// A previously valid slave-kernel entry went missing or changed slots.
// Invalidate all published snapshots together, including an unsent request.
static void nxBatteryInterrupted() {
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    const auto port = gNxBattery.interrupted();
    IOLockLock(lock);
#if defined(NX729J_ADSP) && NX729J_ADSP
    nxPortUnsent = false;
    nxHidQueued=false;
    nxHidWatch.lose(nx_hid_watch::Link);
#endif
    nxPortPending = false;
    nxPortDiagnostic = false;
    nxPortView = port;
    nxInputPending = false;
    nxInputView = gNxBattery.inputView();
    nxPowerPending = 0;
    nxPowerView = gNxBattery.powerView();
    nxCycles = {};
    nxPanPending = false;
    nxPanRefresh=0;
    nxPanPairs={};
    nxPanView = gNxBattery.panView();
    nxSensorsPending = false;
    nxSensorsView = gNxBattery.sensorView();
    nxDomainPending=0;
    nxDomainView=gNxBattery.domainView();
    nxTrialPending = 0;
    nxTrialView = gNxBattery.trialView();
    nxAltReading = {};
    nxPanCause = {};
    nxBatteryReading = nx_battery::Reading::capture(gNxBattery.report);
    IOLockUnlock(lock);
}
// Reserve one second for the worker and four for UCSI before refresh.
static unsigned nxPortWindow(uint64_t now) {
    constexpr uint64_t limit = nx_battery::Sample::refreshMs - nx_ucsi::Query::budgetMs - 1000;
    if (nxBatteryReading.phase != nx_battery::Sample::Complete ||
        nxBatteryReading.completedMs < nxBatteryReading.sampledMs ||
        now < nxBatteryReading.completedMs || now - nxBatteryReading.completedMs >= limit ||
        now - nxBatteryReading.sampledMs >= nx_battery::Reading::maxAgeMs) return 0;
    return unsigned(limit - (now - nxBatteryReading.completedMs));
}
static unsigned nxConnectorWindow(uint64_t now) {
    if (!nxPortDiagnostic) return nxPortWindow(now);
    if (nxBatteryReading.phase != nx_battery::Sample::Stopped ||
        now < nxPortVerifiedAt || now-nxPortVerifiedAt >= 1000) return 0;
    return unsigned(1000 - (now-nxPortVerifiedAt));
}

enum class NxManual { Connector, Current, Notifications, Sensors, Trial, Power, Domain, Refresh };
static nx_display_usb::Resubscribe::Pair nxDisplayPair(uint64_t now) {
    return nx_display_usb::Resubscribe::capture(nxAltReading,nxPanView,nxPortView,
                                                nxInputView,nxBatteryReading,now);
}
static bool nxRefreshReady(uint64_t now,unsigned gen,bool dequeue) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    return gen && gen==nxPortView.generation && nxStagedBoot() && nxStagedPmicReady(dequeue) &&
        !nxHidWatch.running() && nxHidWatch.phase!=nx_hid_watch::Armed &&
        !nxTrialView.uncertain && !nxSensorsView.live(now) && !nxTrialView.running() &&
        nxPortWindow(now)>NxPan::timeoutMs-nx_ucsi::Query::budgetMs &&
        nxPanPairs.accepts(nxDisplayPair(now),now);
#else
    (void)now; (void)gen; (void)dequeue;
    return false;
#endif
}
// Requires nxBatteryLock. Never enqueue a sensor request while a PAN
// notification or a command for a different client is outstanding.
static bool nxManualBusy(bool sensors) {
    return nxPortPending || nxInputPending || nxPanPending || nxSensorsPending ||
           nxDomainPending || nxDomainView.running() ||
           nxPowerPending || nxPowerView.phase==NxPower::View::Running ||
           nxTrialPending || nxTrialView.running() ||
           nxPanView.state == NxPan::Enabling ||
           (sensors && (nxPanView.waiting ||
                        (nxPanView.state == NxPan::Listening && nxPanView.notices != nxPanView.confirmed))) ||
           nxPortView.phase == nx_ucsi::View::Running ||
           nxInputView.phase == NxInputView::Running || nxSensorsView.phase == NxSensors::Running;
}
// The battery refresh interval alone is not an invitation to sample
// after a staged UCSI timeout. This is also used by passive SSH reads.
static unsigned nxPmicWindow(uint64_t now) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxStagedBoot() && (nxManualBusy(true) || !nxStagedPmicReady(false))) return 0;
#endif
    return nxPortWindow(now);
}
static int nxManualSubmit(NxManual kind, unsigned request=0, bool initial=false) {
    // Acquire the published worker before reading its immutable mode.
    if (nx_battery_request(0) != 3) return -ENOTSUP;
#if defined(NX729J_ADSP) && NX729J_ADSP
    const bool staged = nxStagedBoot();
    const bool extra=kind==NxManual::Sensors || kind==NxManual::Trial || kind==NxManual::Domain;
    if (staged && kind==NxManual::Connector) return -ENOTSUP;
    if (!staged && (kind==NxManual::Domain || kind==NxManual::Refresh)) return -ENOTSUP;
#else
    if (kind==NxManual::Domain || kind==NxManual::Refresh) return -ENOTSUP;
#endif
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return -ENOTSUP;
    IOLockLock(lock);
    const auto now = nxBatteryClock();
    int rc = 0;
    const bool input = kind == NxManual::Current;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxHidWatch.running() || (extra && nxHidWatch.phase==nx_hid_watch::Armed)) rc = -EBUSY;
    else if (staged && extra && !nxDomainReady(false)) rc=-ENOTSUP;
    else if (staged && (kind==NxManual::Notifications ? !nxStagedPanReady(false) :
                                                   !nxStagedPmicReady(false))) rc = -ENOTSUP;
    else
#endif
    if (nxManualBusy(kind == NxManual::Sensors || kind == NxManual::Trial || kind == NxManual::Domain ||
                     kind == NxManual::Power ||
                     kind == NxManual::Current)) rc = -EBUSY;
    else if (kind==NxManual::Domain) {
        if (request!=1 && request!=2) rc=-EINVAL;
        else if (!nxDomainView.available(request)) rc=-EALREADY;
        else if (nxTrialView.uncertain || nxTrialView.error) rc=-EIO;
        else if (!nxPortWindow(now) || nxSensorsView.live(now)) rc=-EAGAIN;
        else {nxPortRequestedAt=now; nxDomainPending=request;}
    }
    else if (kind == NxManual::Power) {
        const unsigned field=request;
        if (!NxPower::bit(field)) rc=-EINVAL;
        else if (initial && (field!=NxPower::Cycles || nxPowerView.generation ||
                             nxCycles.accepted || !nxBatteryReading.publishable())) rc=-EALREADY;
        else if ((nxPowerView.blocked&NxPower::bit(field)) || nxPowerView.generation==UINT32_MAX) rc=-EIO;
        else if (!nxPortWindow(now) || nxPowerView.phase==NxPower::View::Offline) rc=-EAGAIN;
        else {
            nxPortRequestedAt=now;
            nxPowerPending=field;
        }
    }
    else if (kind == NxManual::Trial) {
        const unsigned trial=nx_trial_kind(request);
        if (!nx_trial_request_valid(request)) rc = -EINVAL;
#if defined(NX729J_ADSP) && NX729J_ADSP
        else if (staged && !nx_trial_round(request)) rc=-EINVAL;
#endif
        else if (nxTrialView.uncertain) rc = -EIO;
        else if (nxTrialView.attempted & (1u << (trial-1))) rc = -EALREADY;
        else if (nx_trial_round(request) &&
                 (nx_trial_round(request)!=nxSensorsView.round+1 ||
                  nx_trial_tried(request)!=nxTrialView.attempted ||
                  (nxTrialView.phase!=NxTrial::Off && (nxTrialView.phase!=NxTrial::Ready ||
                   !nxTrialView.stopped || !nxTrialView.closed || nxTrialView.error)))) rc = -EAGAIN;
        else if (!nxPortWindow(now) ||
                 !(NxTrial::options(nxSensorsView, nxTrialView, now) & (1u << (trial-1)))) rc = -EAGAIN;
        else {
            nxPortRequestedAt = now;
            nxTrialPending = trial;
        }
    }
    else if (kind == NxManual::Sensors) {
        const bool renew = nxSensorsView.canRenew(now);
        if (nxSensorsView.phase == NxSensors::Stopped || nxTrialView.uncertain) rc = -EIO;
        else if (nxSensorsView.phase == NxSensors::Complete && !renew) rc = -EALREADY;
        else if ((!renew && nxSensorsView.phase != NxSensors::Idle) || !nxPortWindow(now)) rc = -EAGAIN;
        else {
            nxPortRequestedAt = now;
            nxSensorsPending = true;
        }
    }
    else if (kind==NxManual::Refresh) {
        if (nxPanView.refreshBase) rc=-EALREADY;
        else if (!nxRefreshReady(now,request,false)) rc=-EAGAIN;
        else {nxPortRequestedAt=now; nxPanPending=true; nxPanRefresh=request;}
    }
    else if (kind == NxManual::Notifications) {
        if (nxPanView.state == NxPan::Failed) rc = -EIO;
        else if (nxPanView.state != NxPan::Off) rc = -EALREADY;
        else if (nxPortWindow(now) <= NxPan::timeoutMs - nx_ucsi::Query::budgetMs ||
                 !nxAltReading.listening) rc = -EAGAIN;
        else {
            nxPortRequestedAt = now;
            nxPanPending = true;
        }
    }
    else if (input ? nxInputView.phase == NxInputView::Failed : nxPortView.phase == nx_ucsi::View::Failed)
        rc = -EIO;
    else if (!(input ? nxPortWindow(now) : nxConnectorWindow(now)) ||
             (input ? nxInputView.phase == NxInputView::Offline : nxPortView.phase == nx_ucsi::View::Offline))
        rc = -EAGAIN;
    else {
        nxPortRequestedAt = now;
        if (input) nxInputPending = true;
        else nxPortPending = true;
    }
    IOLockUnlock(lock);
    if (!rc) wake(kEvSend);
    return rc;
}
extern "C" int nx_ucsi_submit(void) { return nxManualSubmit(NxManual::Connector); }
extern "C" int nx_usb_input_submit(void) { return nxManualSubmit(NxManual::Current); }
extern "C" int nx_power_sensor_submit(unsigned field) { return nxManualSubmit(NxManual::Power,field); }
// The staged power publisher may enqueue this optional GET only after
// becoming live. Any manual property request takes precedence. No wire
// transaction can be retried by the publisher, even if it later expires.
extern "C" int nx_battery_cycle_start(void) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxStagedBoot()) return nxManualSubmit(NxManual::Power,NxPower::Cycles,true);
#endif
    return -ENOTSUP;
}
extern "C" int nx_pan_submit(void) { return nxManualSubmit(NxManual::Notifications); }
extern "C" int nx_pan_refresh_submit(unsigned gen) {return nxManualSubmit(NxManual::Refresh,gen);}
extern "C" int nx_pan_refresh_text(char *buf,size_t bytes) {
    if (!buf || !bytes) return 0;
    const char *state="offline";
    unsigned gen=0, base=0, notices=0;
    if (auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        const auto now=nxBatteryClock();
        const auto &pan=nxPanView;
        base=pan.refreshBase;
        notices=pan.notices;
        if (pan.state==NxPan::Failed) state="failed";
        else if (nxPanRefresh) state="pending";
        else if (base) state=pan.state==NxPan::Enabling ? "enabling" :
            pan.waiting || pan.confirmed!=notices ? "acking" :
            notices==base ? "quiet" : "notified";
        else if (!nxManualBusy(true) && nxRefreshReady(now,nxPortView.generation,false)) {
            gen=nxPortView.generation; state="ready";
        } else if (pan.state==NxPan::Listening) state="idle";
        IOLockUnlock(lock);
    }
    const int n=snprintf(buf,bytes,"pan_refresh=%s gen=%u base=%u notices=%u",state,gen,base,notices);
    if (n<=0 || size_t(n)>=bytes) {buf[0]=0; return 0;}
    return n;
}
extern "C" int nx_domain_submit(unsigned which) {return nxManualSubmit(NxManual::Domain,which);}
extern "C" int nx_domains_text(char *buf,size_t size) {
    if (!buf || !size) return 0;
    NxDomains::View v{};
    unsigned pending=0,window=0;
    uint64_t now=0;
    if (auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        now=nxBatteryClock();
        v=nxDomainView;
        pending=nxDomainPending;
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (nxStagedBoot() && nxDomainReady(false) && !nxManualBusy(true) &&
            !nxSensorsView.live(now) && !nxTrialView.uncertain && !nxTrialView.error &&
            (v.available(1) || v.available(2))) window=nxPortWindow(now);
#endif
        IOLockUnlock(lock);
    }
    const int n=snprintf(buf,size,"pdr=1 sensor=%s audio=%s error=%u/%u closed=%u/%u window_ms=%u",
        pending==1?"pending":v.sensor.label(now),pending==2?"pending":v.audio.label(now),
        unsigned(v.sensor.error),unsigned(v.audio.error),unsigned(v.sensor.closed),
        unsigned(v.audio.closed),window);
    if (n<=0 || size_t(n)>=size) {buf[0]=0;return -1;}
    return n;
}
extern "C" int nx_sensors_submit(void) { return nxManualSubmit(NxManual::Sensors); }
extern "C" int nx_trial_submit(unsigned which) { return nxManualSubmit(NxManual::Trial, which); }
extern "C" int nx_trial_text(char *buf, size_t size) {
    if (!buf || !size) return 0;
    NxTrial::View v{};
    unsigned pending = 0, window = 0, options = 0, round = 0;
    bool online = false;
    const auto now = nxBatteryClock();
    if (auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        if (!nxSensorsPending && nxSensorsView.phase!=NxSensors::Running) v = nxTrialView;
        pending = nxTrialPending;
        if (!nxSensorsPending && nxSensorsView.phase==NxSensors::Complete) round=nxSensorsView.round+1;
        online = nxSensorsView.live(now);
        if (!nxManualBusy(true)) {
            options = NxTrial::options(nxSensorsView, v, now);
#if defined(NX729J_ADSP) && NX729J_ADSP
            if (nxStagedBoot() && !nxDomainReady(false)) options=0;
#endif
            if (options) window = nxPortWindow(now);
        }
        IOLockUnlock(lock);
    }
    const char *state = pending ? "pending" : v.phase == NxTrial::Off && !online ? "offline" : v.state(now);
    const unsigned kind = pending ? pending : v.kind < nx_qsh::Count ? v.kind+1 : 0;
    const int n = snprintf(buf, size, "sample=%s kind=%u tried=%02x options=%02x window_ms=%u"
                           " round=%u err=%u stopped=%u closed=%u uncertain=%u", state, kind, v.attempted,
                           options, window, round, pending ? 0 : unsigned(v.error), !pending && v.stopped ? 1u : 0u,
                           !pending && v.closed ? 1u : 0u, !pending && v.uncertain ? 1u : 0u);
    if (n<=0 || size_t(n)>=size || pending || !v.fresh(now)) return n;
    const int more = snprintf(buf+n, size-size_t(n), " count=%u accuracy=%u data=%d,%d,%d axis=%s age_ms=%u",
                              v.count, v.sample.accuracy, v.sample.xyz[0], v.sample.xyz[1], v.sample.xyz[2],
                              nx_qsh::Posture::name(v.axis), unsigned(now-v.received));
    if (more<=0 || size_t(more)>=size-size_t(n)) { buf[0]=0; return 0; }
    return n+more;
}
extern "C" int nx_sensors_text(char *buf, size_t size) {
    if (!buf || !size) return 0;
    NxSensors::View v{};
    bool pending = false;
    unsigned window = 0;
    const auto now = nxBatteryClock();
    if (auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        v = nxSensorsView;
        pending = nxSensorsPending;
        if ((v.phase == NxSensors::Idle || v.canRenew(now)) && !nxManualBusy(true)) window = nxPortWindow(now);
#if defined(NX729J_ADSP) && NX729J_ADSP
        if (nxStagedBoot() && !nxDomainReady(false)) window=0;
#endif
        IOLockUnlock(lock);
    }
    if (pending || !v.live(now))
        return snprintf(buf, size, "sensors=%s sent=%u err=%u window_ms=%u",
                        pending ? "pending" : v.state(now), pending ? 0u : v.sent, unsigned(v.error), window);
    using nx_qsh::modelName;
    static_assert(nx_qsh::Count == 6, "Update cached sensor format for new sensor types");
    return snprintf(buf, size,
                    "sensors=ready sent=%u err=0 window_ms=0 done=%02x present=%02x available=%02x"
                    " physical=%02x primary=%02x stream=%02x change=%02x hlos_bad=%02x dri_known=%02x dri=%02x"
                    " eligible=%02x models=%s,%s,%s,%s,%s,%s age_ms=%u round=%u",
                    v.sent, v.done, v.present, v.available, v.physical, v.primary, v.continuous, v.onChange,
                    v.incompatible, v.driKnown, v.dri, v.eligible,
                    modelName(v.model[0]), modelName(v.model[1]), modelName(v.model[2]),
                    modelName(v.model[3]), modelName(v.model[4]), modelName(v.model[5]),
                    unsigned(now - v.sampled),v.round+1);
}
extern "C" int nx_altmode_text(char *buf, size_t bytes) {
    if (!buf || !bytes) return 0;
    nx_alt::Sample a{};
    NxPan::View pan{};
    nx_ucsi::View port{};
    bool pending = false;
    if (auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        a = nxAltReading;
        pan = nxPanView;
        port = nxPortView;
        pending = nxPortPending || nxPanPending;
        IOLockUnlock(lock);
    }
    const auto now = nxBatteryClock();
    const int n = a.format(buf, bytes, now, snprintf);
    if (n<=0 || !a.fresh(now)) return n;
    const auto target = nx_dp_switch::Target::select(a,pan,port,pending,now);
    const auto route = nx_qmp::Route::select(a,pan,port,pending,now);
    const int more = snprintf(buf+n, bytes-size_t(n),
                              " aux_target=%s gate=%s gen=%u qmp_plan=%s usb_data=%s qmp_gen=%u applied=0",
                              nx_dp_switch::name(target.path),target.reason,target.generation,
                              route.name(),route.role(),route.generation);
    if (more<=0 || size_t(more)>=bytes-size_t(n)) { buf[0]=0; return 0; }
    return n+more;
}
extern "C" int nx_pan_text(char *buf, size_t size) {
    NxPan::View v{};
    bool online = false, pending = false;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (lock) {
        IOLockLock(lock);
        v = nxPanView;
        online = nxAltReading.listening;
        pending = nxPanPending;
        IOLockUnlock(lock);
    }
    const char *state = !online && v.state != NxPan::Failed ? "offline" : pending ? "pending" : v.name();
    return snprintf(buf, size, "pan=%s wait=%u notices=%u confirmed=%u err=%u",
                    state, unsigned(v.waiting), v.notices, v.confirmed, unsigned(v.error));
}
extern "C" int nx_pan_rx_text(char *buf, size_t bytes) {
    nx_alt::PanRx rx{};
    if (auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        rx = nxPanView.rx;
        IOLockUnlock(lock);
    }
    return rx.format(buf,bytes,nxBatteryClock(),snprintf);
}
// The first invalidator of this exact PAN. Unlike the query trace this
// includes asynchronous doorbells between GETs. Never issues a request.
extern "C" int nx_pan_cause_text(char *buf, size_t bytes) {
    if (!buf || !bytes) return 0;
    nx_battery::PanCause c{};
    unsigned events=0;
    if (auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        if (nxAltReading.listening && nxAltReading.events) {
            events=nxAltReading.events;
            c=nxPanCause;
        }
        IOLockUnlock(lock);
    }
    const int n=snprintf(buf,bytes,
        "pan_cause=1 events=%u reason=%s delay_ms=%u gen=%u in_flight=%u "
        "cci=%08x cc=%d status=%08x err=%u",
        events,c.name(),c.delayMs,c.generation,unsigned(c.inFlight),c.cci,c.cc,c.status,c.error);
    if (n<=0 || size_t(n)>=bytes) { buf[0]=0; return 0; }
    return n;
}

// Successful submissions wake the worker after dropping the view lock.
// Don't issue a stale queued command after a worker stall.
static void nxPortService() {
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOLockLock(lock);
    // A concurrent submit can timestamp a new request while we wait
    // for this lock. Sample the clock with that same queue snapshot.
    const auto now = nxBatteryClock();
    // A cable event can withdraw the battery sample between enqueue
    // and this worker pass. Existing wire transactions still drain.
    const bool timely = nxBatteryReading.phase == nx_battery::Sample::Complete &&
                        now >= nxPortRequestedAt && now - nxPortRequestedAt < 1000;
    const uint64_t queuedAt = nxPortRequestedAt;
    bool quiet = true;
    bool yielded = false;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxHidQueued) nxHidDequeue(now);
    // GLINK may already have received a new port-0 event since the
    // sysctl caller saw the previous, fully acknowledged notification.
    // Only this worker may inspect the live subscription. Do not block
    // maintenance of requests which were already submitted to the wire.
    const bool extra=nxSensorsPending || nxTrialPending || nxDomainPending ||
                     nxSensorsView.phase==NxSensors::Running || nxTrialView.running() || nxDomainView.running();
    if (nxStagedBoot() && (nxPortPending || nxInputPending || nxPowerPending || nxPanPending || extra)) {
        const auto live = gNxBattery.panView();
        quiet = live.state==nxPanView.state && live.state!=NxPan::Failed &&
                live.state!=NxPan::Enabling && !live.error && !live.waiting &&
                live.notices==live.confirmed && live.notices==nxPanView.notices;
        if (!quiet) {
            if (nxPortPending && nxStagedYieldToPan(live)) {
                nxPortPending=0;
                yielded=true;
            }
            nxPanView=live;
        }
    }
#endif
    const bool registration=nxPortPending==nx_ucsi::Query::registerRequest;
    if (registration && (nxPortDiagnostic || !nxPortView.events.basic || nxPortView.events.enabled ||
        !nxBatteryReading.publishable() || !nxAltReading.listening || nxPanView.state!=NxPan::Listening ||
        !nxPortWindow(now))) quiet=false;
    const bool take = quiet && nxPortPending && (timely ||
        (nxPortDiagnostic && gNxBattery.connectorOnly() && nxConnectorWindow(now) &&
         now>=nxPortRequestedAt && now-nxPortRequestedAt<1000));
    const bool enableNotifications = take && nxPortPending == nx_ucsi::Query::notifyRequest;
    bool pmic = quiet && timely;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (pmic && (nxInputPending || nxPowerPending) && nxStagedBoot())
        pmic = nxStagedPmicReady(true);
#endif
    const bool takeInput = nxInputPending && pmic;
    const unsigned power = pmic ? nxPowerPending : 0;
    const unsigned expiredPower = pmic ? 0 : nxPowerPending;
    bool takePan = nxPanPending && quiet && timely;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (takePan && nxStagedBoot())
        takePan = nxPanRefresh ? nxRefreshReady(now,nxPanRefresh,true) : nxStagedPanReady(true);
#endif
    bool permit=true;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxStagedBoot() && extra) permit=quiet && nxDomainReady(true);
#endif
    const bool takeSensors = nxSensorsPending && timely && permit;
    const unsigned domain=timely && permit ? nxDomainPending : 0;
    if (domain) (domain==1?nxDomainView.sensor:nxDomainView.audio).phase=NxDomains::Waiting;
    nxDomainPending=0;
    const unsigned trial = timely && permit ? nxTrialPending : 0;
    const bool newTrial = nxTrialPending != 0;
    const bool expiredPort = nxPortPending && !take;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (nxPortPending)
        nxPortUnsent = nxStagedBoot() && expiredPort && !nxPortView.error &&
                       now >= queuedAt && now - queuedAt >= 1000 &&
                       ((nxPortDiagnostic && gNxBattery.connectorOnly()) ||
                        (!nxPortDiagnostic && nxPortWindow(now))) &&
                       (nxPortView.phase == nx_ucsi::View::Idle || nxPortView.phase == nx_ucsi::View::Ready ||
                        nxPortView.phase == nx_ucsi::View::Expired);
#endif
    const bool expiredInput = nxInputPending && !pmic;
    if (expiredPort) nxPortView = {nx_ucsi::View::Expired, nxPortView.generation};
    if (expiredInput) nxInputView = {NxInputView::Expired, nxInputView.generation};
    if (nxPowerPending) {
        nxPowerView = {power ? NxPower::View::Running : NxPower::View::Expired,
                       nxPowerView.generation+unsigned(power!=0),nxPowerPending,nxPowerView.blocked};
        nxPowerPending=0;
    }
    const unsigned refresh=takePan ? nxPanRefresh : 0;
    nxPanRefresh=0;
    if (takePan) {
        nxPanView.state = NxPan::Enabling;
        if (refresh) nxPanPairs={};
    }
    if (takeSensors) {
        nxSensorsView = {};
        nxSensorsView.phase = NxSensors::Running;
    }
    if (newTrial) {
        const auto tried = nxTrialView.attempted;
        nxTrialView = {};
        nxTrialView.attempted = tried;
        if (trial) {
            nxTrialView.kind = trial-1;
            nxTrialView.phase = NxTrial::Arming;
            nxTrialView.attempted |= 1u << (trial-1);
        }
    }
    nxTrialPending = 0;
    if (take) {
        nxPortView.phase = nx_ucsi::View::Running;
        nxPortView.contract = {};
    }
    if (takeInput) {
        nxInputView.phase = NxInputView::Running;
        if (nxInputView.generation != UINT32_MAX) ++nxInputView.generation;
    }
    nxPortPending = nxInputPending = nxPanPending = nxSensorsPending = false;
    IOLockUnlock(lock);
    // A retained HPD IRQ may have left the worker's old GET intact.
    // A request yielded before dispatch must never republish that role.
    gNxBattery.expireQueued(expiredPort || yielded,expiredInput,newTrial,expiredPower);
    auto pan = gNxBattery.notifications(gGlink, takePan, queuedAt, refresh);
#if defined(NX729J_ADSP) && NX729J_ADSP
    bool late=false;
    auto view = gNxBattery.connector(gGlink, take, queuedAt, enableNotifications,
                                     nxStagedBoot() ? &late : nullptr,take && registration);
#else
    auto view = gNxBattery.connector(gGlink, take, queuedAt, enableNotifications);
#endif
    auto input = gNxBattery.input(gGlink, takeInput);
    auto powerView = gNxBattery.power(gGlink,power);
    auto domains=gNxBattery.checkDomains(gGlink,domain,permit,nxSensorSendNow);
    auto sensors = gNxBattery.discover(gGlink, takeSensors, nxSensorSendNow,permit);
    auto sample = gNxBattery.trial(gGlink, trial, nxSensorSendNow,permit);
    auto alt = gNxBattery.altMode();
    const auto cause = gNxBattery.panCause();
    IOLockLock(lock);
    nxPortDiagnostic = gNxBattery.connectorOnly();
    nxPortVerifiedAt = now;
#if defined(NX729J_ADSP) && NX729J_ADSP
    if (late && take && !nxPortPending && !nxPortView.error && nxPortRequestedAt==queuedAt)
        nxPortUnsent=true;
#endif
    if (nxBatteryReading.phase == nx_battery::Sample::Stopped) {
        if (!nxPortDiagnostic) view = {};
        input = {}; alt = {}; pan = {}; sensors = {}; powerView = {};
        domains.invalidate();
        nxTrialWithdraw();
        sample = nxTrialView;
    }
    // Publish carrier changes and the invalidated role/current together.
    nxAltReading = alt;
    nxPanCause = cause;
    nxPanView = pan;
    nxPortView = view;
    nxInputView = input;
    nxPanPairs.record(nxDisplayPair(nxBatteryClock()));
    nxPowerView = powerView;
    if (nxBatteryReading.phase==nx_battery::Sample::Stopped ||
        nxBatteryReading.phase==nx_battery::Sample::Expired || nxPortDiagnostic)
        nxCycles={};
    else nxCycles.observe(powerView,nxBatteryClock());
    nxBatteryReading.cycles=nxCycles.value;
    nxDomainView=domains;
    nxSensorsView = sensors;
    nxTrialView = sample;
    IOLockUnlock(lock);
}

extern "C" int nx_power_sensor_text(char *buf,size_t size) {
    if (!buf || !size) return 0;
    const auto now=nxBatteryClock();
    NxPower::View v{};
    unsigned pending=0,window=0;
    if (auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        pending=nxPowerPending;
        v=nxPowerView;
        if (!nxManualBusy(true) && v.phase!=NxPower::View::Offline) window=nxPmicWindow(now);
        IOLockUnlock(lock);
    }
    if (pending || !v.fresh(now))
        return snprintf(buf,size,"power=%s gen=%u field=%u blocked=%02x err=%u window_ms=%u",
                        pending?"pending":v.name(now),v.generation,pending?pending:v.field,
                        v.blocked,pending?0u:v.error,window);
    return snprintf(buf,size,"power=ready gen=%u field=%u blocked=%02x raw=%d age_ms=%u window_ms=%u",
                    v.generation,v.field,v.blocked,v.raw,unsigned(now-v.sampled),window);
}

extern "C" int nx_usb_input_text(char *buf, size_t size) {
    NxInputView v{};
    bool pending = false;
    unsigned window = 0;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    const auto now = nxBatteryClock();
    if (lock) {
        IOLockLock(lock);
        v = nxInputView;
        pending = nxInputPending;
        window = nxPmicWindow(now);
        IOLockUnlock(lock);
    }
    if (pending || !v.fresh(now))
        return snprintf(buf, size, "usb_input=%s gen=%u err=%u window_ms=%u",
                        pending ? "pending" : v.name(now), v.generation, v.error, window);
    return snprintf(buf, size, "usb_input=ready gen=%u uv=%d ua=%d age_ms=%u window_ms=%u",
                    v.generation, v.uv, v.ua, unsigned(now-v.sampled), window);
}

static nx_ucsi::View nxPortCopy(bool &pending, bool &diagnostic, unsigned *window=nullptr,
                               bool requirePanAck=false) {
    pending = false;
    diagnostic = false;
    if (window) *window = 0;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return {};
    const auto now = nxBatteryClock();
    IOLockLock(lock);
    auto view = nxPortView;
    pending = nxPortPending || (requirePanAck && (nxPanView.state==NxPan::Failed ||
               nxPanView.waiting || nxPanView.notices!=nxPanView.confirmed));
    if (window) *window = nxConnectorWindow(now);
    diagnostic = nxPortDiagnostic;
    if (diagnostic && !nxConnectorWindow(now)) view = {};
    IOLockUnlock(lock);
    return view;
}
extern "C" bool nx_ucsi_connection(uint32_t *generation, uint32_t *status) {
    if (generation) *generation = 0;
    if (status) *status = 0;
    if (!generation || !status || generation==status) return false;
    bool pending, diagnostic;
    const auto v = nxPortCopy(pending,diagnostic,nullptr,true);
    if (pending || diagnostic || !v.fresh(nxBatteryClock())) return false;
    *generation = v.generation;
    *status = v.status;
    return true;
}
// Bracket the SPMI observation in WifiProbe with two immutable snapshots.
// No callback into the GLINK worker, hardware reads or role change here.
#if defined(NX729J_ADSP) && NX729J_ADSP
// A successful GET followed by a new voltage/current pair on this exact
// attachment. A new input request or connector event revokes the pair.
// Neither current alone nor a historical battery report grants host mode.
template<bool audit>
static uint32_t nxHostInputGeneration(uint32_t generation) {
    // Separate compile-time limits. No caller can select a voltage range
    // through a request or substitute a cached RDO for the measured pair.
    constexpr int32_t maxUv=audit ? 9500000 : 5500000;
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !generation) return 0;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const auto &p=nxPortView;
    const auto &i=nxInputView;
    const auto b=nxBatteryReading.fresh(now,nx_battery::Reading::maxAgeMs);
    const bool ready=nxStagedBoot() && nxStagedPmicReady(false) && !nxManualBusy(true) &&
        p.generation==generation;
    bool valid=ready && p.fresh(now) && !p.error && p.events.enabled &&
        p.events.basic && p.events.connectors==1 && p.events.indications==p.events.confirmed &&
        nx_qmp::idlePoweredUsb2(nxAltReading,nxPanView,p,now) &&
        b.publishable() && b.usb==1 && i.fresh(now) && !i.error &&
        i.sampled>p.sampled && i.uv>=4500000 && i.uv<=maxUv && i.ua>=0;
    if constexpr (audit) {
        // The passive worker may also inspect a source attachment.
        // No current or voltage measurement grants a controller lease.
        if (ready && p.status==nx_otg::sourceWord)
            valid=nx_otg::quiet(nxAltReading,nxPanView) &&
                  nx_otg::inspect(p,i,b,now)==nx_otg::Observation::Near5V;
    }
    const uint32_t result=valid?i.generation:0;
    IOLockUnlock(lock);
    return result;
}
extern "C" uint32_t nx_host_input(uint32_t generation) {
    return nxHostInputGeneration<false>(generation);
}
// Separate, short-lived HID path. Never use the wider passive audit
// limits for a live device. This returns a measurement serial only, not
// ownership of the PHY, a DMA grant or permission to change VBUS.
extern "C" uint32_t nx_hid_input(uint32_t generation) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !generation) return 0;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const auto &p=nxPortView;
    const auto &i=nxInputView;
    const auto b=nxBatteryReading.fresh(now,nx_battery::Reading::maxAgeMs);
    const bool ready=nxStagedBoot() && nxStagedPmicReady(false) && !nxManualBusy(true) &&
        p.generation==generation && p.fresh(now) && !p.error && p.events.enabled &&
        p.events.basic && p.events.connectors==1 && p.events.indications==p.events.confirmed &&
        b.publishable() && b.phase==6 && b.deciC>=50 && b.deciC<=420 && b.percent>=20 &&
        i.fresh(now) && !i.error && i.sampled>p.sampled && i.uv>=4750000 && i.uv<=5250000;
    const bool source=p.status==nx_otg::sourceWord;
    const bool valid=ready && (source ?
        nx_otg::quiet(nxAltReading,nxPanView) &&
        nx_otg::inspect(p,i,b,now)==nx_otg::Observation::Near5V :
        nx_qmp::idlePoweredUsb2(nxAltReading,nxPanView,p,now) && b.usb==1 && i.ua>=0);
    const uint32_t result=valid?i.generation:0;
    IOLockUnlock(lock);
    return result;
}
// Plain powered dock, no display assignment. This token does not imply
// running QMP hardware. The owner must independently establish it.
static uint32_t nxPipeGeneration(uint32_t generation,bool companion) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !generation) return 0;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const auto &p=nxPortView;
    const auto &i=nxInputView;
    const auto b=nxBatteryReading.fresh(now,nx_battery::Reading::maxAgeMs);
    const bool ready=nxStagedBoot() && nxStagedPmicReady(false) && !nxManualBusy(true) &&
        !nxHidQueued && !nxHidWatch.running() &&
        (nxHidWatch.phase!=nx_hid_watch::Armed ||
         (companion && nxHidWatch.mode==nx_hid_watch::Dock && nxHidWatch.root==generation &&
          (!nxHidWatch.notices || nxHidWatch.usbMux()) &&
          nxHidWatch.samePan(nxAltReading,nxPanView) && nxHidWatch.first==i.generation &&
          now>=nxHidWatch.since && now-nxHidWatch.since<nxHidWatch.armMs &&
          p.sampled==nxHidWatch.port.sampled && nxHidWatch.sameEvents(p) &&
          i.sampled==nxHidWatch.input.sampled && nxHidWatch.input.uv==i.uv &&
          nxHidWatch.input.ua==i.ua && nxHidWatch.route(nxAltReading,nxPanView,p,now))) &&
        p.generation==generation && nx_pipe::port(nxAltReading,nxPanView,p,now) &&
        b.publishable() && b.usb==1 && b.completedMs && b.completedMs<=p.sampled &&
        p.sampled-b.completedMs<5000 && b.deciC>=50 && b.deciC<=420 && b.percent>=20 &&
        i.fresh(now) && !i.error && i.sampled>p.sampled && i.ua>=0 && i.ua<INT32_MAX &&
        i.uv>=4750000 && i.uv<=5250000;
    const uint32_t result=ready?i.generation:0;
    IOLockUnlock(lock);
    return result;
}
extern "C" uint32_t nx_ss_input(uint32_t generation) {return nxPipeGeneration(generation,false);}
extern "C" uint32_t nx_ss_hid_input(uint32_t generation) {return nxPipeGeneration(generation,true);}
// Passive audit only. A powered dock measured at 8502000 uV may be
// inspected, but remains ineligible for the live host operation.
extern "C" uint32_t nx_host_audit_input(uint32_t generation) {
    return nxHostInputGeneration<true>(generation);
}
// Dedicated telemetry only. A high, expired or withdrawn HPD indication
// must never masquerade as an idle DP mux for nx_hid_input or nx_host_input.
template<bool trial,bool independent=false,bool aux=false>
static uint32_t nxScreenInputGeneration(uint32_t generation) {
    auto *lock=__atomic_load_n(&nxBatteryLock,__ATOMIC_ACQUIRE);
    if (!lock || !generation) return 0;
    IOLockLock(lock);
    const auto now=nxBatteryClock();
    const auto &p=nxPortView;
    const auto &i=nxInputView;
    const auto b=nxBatteryReading.fresh(now,nx_battery::Reading::maxAgeMs);
    const bool valid=nxStagedBoot() && nxStagedPmicReady(false) && !nxManualBusy(true) &&
        (!aux || (!nxHidQueued && nxHidWatch.phase==nx_hid_watch::Off)) &&
        p.generation==generation && (independent ? nx_display_usb::quietData(nxAltReading,nxPanView,p,now) :
                                   trial ? nx_display_usb::assigned(nxAltReading,nxPanView,p,now,aux)
                                          : nx_display_usb::port(nxAltReading,nxPanView,p,now)) &&
        b.phase==6 && b.publishable() && b.usb==1 && b.completedMs &&
        b.completedMs<=p.sampled && p.sampled-b.completedMs<5000 &&
        b.deciC>=50 && b.deciC<=420 && b.percent>=20 &&
        i.fresh(now) && !i.error && i.sampled>p.sampled &&
        i.uv>=(trial?4750000:4500000) && i.uv<=(trial?5250000:9500000) &&
        i.ua>=0 && i.ua<INT32_MAX;
    const uint32_t result=valid?i.generation:0;
    IOLockUnlock(lock);
    return result;
}
extern "C" uint32_t nx_screen_audit_input(uint32_t generation) {
    return nxScreenInputGeneration<false>(generation);
}
extern "C" uint32_t nx_dpair_input(uint32_t generation) {
    return nxScreenInputGeneration<true,true>(generation);
}
extern "C" uint32_t nx_aux_input(uint32_t generation) {
    return nxScreenInputGeneration<true,false,true>(generation);
}
extern "C" uint32_t nx_screen_hid_input(uint32_t generation) {
    return nxScreenInputGeneration<true>(generation);
}
extern "C" bool nx_port_evidence(nx_alt::Sample *alt, NxPan::View *pan,
                                 nx_ucsi::View *port, uint64_t *at) {
    if (!alt || !pan || !port || !at) return false;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return false;
    IOLockLock(lock);
    *at = nxBatteryClock();
    *alt = nxAltReading;
    *pan = nxPanView;
    *port = nxPortView;
    const bool stable = nxStagedBoot() && nxStagedPmicReady(false) &&
                        !nxManualBusy(true) && port->fresh(*at);
    IOLockUnlock(lock);
    return stable;
}
#endif
extern "C" int nx_ucsi_events_text(char *buf, size_t size) {
    bool pending, diagnostic;
    const auto v=nxPortCopy(pending,diagnostic);
    const auto &e=v.events;
    return snprintf(buf,size,"events gen=%u basic=%u ports=%u enabled=%u indications=%u confirmed=%u "
                    "last_gen=%u last_status=%08x cci=%08x reads=%u bells=%u busy=%u diagnostic=%u "
                    "features=%04x am_count=%u",
                    v.generation,unsigned(e.basic),unsigned(e.connectors),unsigned(e.enabled),
                    e.indications,e.confirmed,e.lastGen,e.lastStatus,v.trace.cci,v.trace.reads,
                    v.trace.notify,unsigned(pending || v.phase==nx_ucsi::View::Running),unsigned(diagnostic),
                    unsigned(e.features),unsigned(e.altModes));
}
// Cached protocol fields, never an authorization or a voltage estimate.
// The connector sample and its registration come from one locked copy.
// A read must not enqueue a GET, request PDOs, or touch the PMIC.
extern "C" int nx_pd_contract_text(char *buf, size_t size) {
    if (!buf || !size) return 0;
    bool pending, diagnostic;
    const auto v=nxPortCopy(pending,diagnostic,nullptr,true);
    const auto now=nxBatteryClock();
    const auto &e=v.events;
    const bool valid=!pending && !diagnostic && v.fresh(now) && !v.error &&
                     v.generation && v.contract.generation==v.generation &&
                     (v.version==0x110 || v.version==0x120);
    int n;
    if (!valid) {
        const char *state=pending ? "pending" : diagnostic ? "diagnostic" :
                          v.fresh(now) ? "unavailable" : v.name(now);
        n=snprintf(buf,size,"pd_cache=%s gen=%u version=%04x err=%u",state,v.generation,v.version,v.error);
    } else {
        const bool cap=e.enabled && e.connectors==1 && e.capGen && e.capGen<=v.generation;
        n=snprintf(buf,size,"pd_cache=ready gen=%u version=%04x status=%08x age_ms=%u "
                   "rdo=%08x bc=%u cap_gen=%u",v.generation,v.version,v.status,
                   unsigned(now-v.sampled),v.contract.rdo,unsigned(v.contract.bc),cap ? e.capGen : 0u);
        if (cap && n>0 && size_t(n)<size) {
            const int more=snprintf(buf+n,size-size_t(n)," attributes=%08x ports=%u features=%04x "
                                    "am_count=%u bc_ver=%04x pd_ver=%04x typec_ver=%04x",
                                    e.attributes,unsigned(e.connectors),unsigned(e.features),unsigned(e.altModes),
                                    unsigned(e.bcVersion),unsigned(e.pdVersion),unsigned(e.typecVersion));
            if (more<=0 || size_t(more)>=size-size_t(n)) { buf[0]=0; return 0; }
            n+=more;
        }
    }
    if (n<=0 || size_t(n)>=size) { buf[0]=0; return 0; }
    return n;
}
extern "C" int nx_ucsi_text(char *buf, size_t size) {
    bool pending, diagnostic;
    unsigned window;
    const auto v = nxPortCopy(pending, diagnostic, &window);
    const char *tag = diagnostic ? " diagnostic=1" : "";
    const auto now = nxBatteryClock();
    if (!pending && v.phase == nx_ucsi::View::Failed) {
        const auto &t = v.trace;
        return snprintf(buf, size, "ucsi=failed gen=%u version=%04x err=%u window_ms=%u "
                        "step=%u elapsed_ms=%u cci=%08x get_rx=%u ack_rx=%u reads=%u notify=%u "
                        "bell_type=%08x bell_cci=%08x%s",
                        v.generation, v.version, v.error, window, t.step, t.elapsedMs,
                        t.cci, t.getRx, t.ackRx, t.reads, t.notify, t.bellType, t.bellCci, tag);
    }
    if (pending || !v.fresh(now))
        return snprintf(buf, size, "ucsi=%s gen=%u version=%04x err=%u window_ms=%u%s",
                        pending ? "pending" : v.name(now), v.generation, v.version, v.error, window, tag);
    return snprintf(buf, size, "ucsi=ready gen=%u version=%04x status=%08x age_ms=%u window_ms=%u%s",
                    v.generation, v.version, v.status, unsigned(now-v.sampled), window, tag);
}
