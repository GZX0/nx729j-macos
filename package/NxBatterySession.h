// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lifetimes: one static owner on the ADSP thread, one QRTR router and one
// GLINK link. The client port is never advertised as a server or reused.
#pragma once
#include "NxBatterySample.h"
#include "NxSensorBurst.h"
#include "NxDomainCheck.h"

namespace nx_battery {
struct Session {
    using Clock = uint64_t (*)();
    static constexpr uint32_t client = 0x5201;
    Sample::View report{};

    bool start(QcomGlink &link, QcomQrtr *q, Clock now, unsigned adsp, unsigned battery) {
        // The ALS and TFTP paths may use the same hooks. Leave them alone.
        if (router || adsp != 2 || (battery != 1 && battery != 2) || !q || !q->send || !now || q->data_hook ||
            q->service_hook || q->local_count > QCOM_QRTR_MAX_LOCAL || link.broken) return false;
        for (uint32_t i = 0; i < q->local_count; ++i) if (q->local[i].port == client) return false;
        if (!probe.start(link, adsp, battery, now) || !sample.begin(adsp, battery, now())) return false;
        router = q;
        clockMs = now;
        qcom_qrtr_set_data_hook(q, receive, this);
        qcom_qrtr_set_service_hook(q, service, this);
        report = sample.poll(now(), pd, false, probe);
        return true;
    }
    bool timed() const {
        return report.phase != Sample::Off && report.phase != Sample::Stopped && report.phase != Sample::Expired;
    }
    bool connectorOnly() const { return probe.phase == Probe::ConnectorOnly; }
    void stream(unsigned serial,uint64_t now) {
        probe.streamEvent=serial;
        probe.streamAt=serial?now:0;
    }
    // Only the worker reads the live state. While manual deadlines or
    // an ACK debt are outstanding retry deferred work within 20 ms. A
    // passive subscription and cached results retain the slow cadence.
    unsigned pollMs() const {
        if (!timed() && !connectorOnly()) return 0;
        const auto &pan=probe.pan.view;
        return probe.connector.running() || probe.input.running() || probe.power.running() ||
               pan.state==nx_alt::Subscription::Enabling ||
               (pan.state==nx_alt::Subscription::Listening && pan.notices!=pan.confirmed) ||
               sensors.running() || sensorPd.deferred() || burst.view.running() || domains.running() ? 20 : 250;
    }
    nx_alt::Sample altMode() const {
        auto sample = probe.alt;
        sample.listening = sample.listening && probe.connected() && timed() && probe.phase != Probe::Stopped;
        return sample;
    }
    PanCause panCause() const { return probe.cause; }
    // ADSP worker only. This never sends or resets a channel. UCSI has
    // no request ID, so a partially sent command cannot be retried.
    nx_ucsi::View interrupted() {
        if (connectorOnly()) probe.phase = Probe::Stopped;
        report = sample.interrupted();
        probe.input.offline();
        probe.power.offline();
        probe.pan.disconnect();
        domains.interrupt();
        sensorPd.interrupt();
        sensors.interrupt();
        burst.interrupt();
        auto &c = probe.connector;
        if (c.running()) c.stop(nx_ucsi::Query::Link);
        c.invalidate();
        const bool listening = probe.alt.listening;
        probe.alt = {};
        probe.cause = {};
        probe.alt.listening = listening;
        return c.view.phase == nx_ucsi::View::Failed ? c.view : nx_ucsi::View{};
    }
    UsbInput::View inputView() const { return probe.input.view; }
    PowerSensors::View powerView() const { return probe.power.view; }
    nx_qsh::Survey::View sensorView() const { return sensors.view; }
    nx_qsh::Burst::View trialView() const { return burst.view; }
    nx_qsh::DomainCheck::View domainView() const {return domains.view;}
    // This endpoint uses only the already identified charger_pd notifier.
    // It does not require (or synthesize) a sensor or sound service.
    template<class Send>
    nx_qsh::DomainCheck::View checkDomains(QcomGlink &link,unsigned which,bool permit,Send sendNow) {
        if (!which && !domains.running() && domains.view.sensor.phase==nx_qsh::DomainCheck::Idle &&
            domains.view.audio.phase==nx_qsh::DomainCheck::Idle) return domains.view;
        const auto now=clockMs ? clockMs() : 0;
        const bool healthy=sensorLink(link,now);
        const bool room=permit && healthy && !sensors.running() && !sensorPd.active() &&
                        !burst.view.running() && burst.clean() && sensorWindow(link,now,domains.running());
        domains.poll(router,pd.peerNode(),pd.peerPort(),now,healthy,room,which,sendNow);
        return domains.view;
    }
    // SSC is optional. It shares the router only on a separate client
    // port and must yield to every PMIC transaction, including PAN ACKs.
    template<class Send>
    nx_qsh::Survey::View discover(QcomGlink &link, bool requested, Send nowSend, bool permit=true) {
        const uint64_t now = clockMs ? clockMs() : 0;
        const bool healthy = sensorLink(link, now);
        const bool window = permit && healthy && !domains.running() &&
                            !burst.view.running() && sensorWindow(link, now, sensors.running());
        using Guard=nx_qsh::SensorDomain;
        using Survey=nx_qsh::Survey;
        // Do not reuse any notifier, query or trial port. No timer can
        // start a round. A failed close or uncertain stop blocks renewal.
        if (requested && window && !sensorPd.active() && burst.clean() &&
            sensors.renew(*router,pd.peerNode(),now)) {
            sensorPd={};
            burst={};
        }
        bool up=false;
        if (sensorPd.active()) {
            if (!healthy) sensorPd.interrupt();
            else {
                const auto state=sensorPd.step(*router,now,sensorWindow(link,now,true),nowSend);
                if (state==Guard::Lost) sensors.lostDomain();
                up=state==Guard::Up;
            }
        }
        sensors.poll(router,pd.peerNode(),now,healthy,window,requested,up,nowSend);
        // Bind only after the SSC endpoint and the full sampling window
        // were checked. The first SSC request must wait for sensor_pd UP.
        if (sensors.running() && !sensorPd.active() &&
            !sensorPd.begin(*router,pd.peerNode(),pd.peerPort(),now,nowSend,sensors.view.round))
            sensors.lostDomain();
        if (healthy) sensors.release(*router,nowSend);
        if (sensorPd.active() && (sensors.view.phase==Survey::Stopped || sensors.view.phase==Survey::Missing ||
            (sensors.view.phase==Survey::Complete && !sensors.view.live(now)))) {
            const bool closed=sensorPd.end(*router,nowSend);
            sensors.domainClosed(up && closed && burst.clean());
        }
        return sensors.view;
    }
    template<class Send>
    nx_qsh::Burst::View trial(QcomGlink &link, unsigned request, Send nowSend, bool permit=true) {
        if (!request && burst.view.phase==nx_qsh::Burst::Off) return burst.view;
        const uint64_t now = clockMs ? clockMs() : 0;
        const bool healthy = sensorLink(link, now);
        const bool window = permit && healthy && !domains.running() &&
                            !sensors.running() && sensorWindow(link, now, burst.view.running());
        return burst.poll(router, sensors, now, healthy, window, request, nowSend);
    }
    // A queued request that aged out was never sent. Do not republish
    // the previous insertion's (still young) data when clearing pending.
    void expireQueued(bool port, bool input, bool trial=false, unsigned power=0) {
        if (port) probe.connector.invalidate();
        if (input) probe.input.invalidate();
        if (trial) burst.discard();
        if (power) probe.power.queuedExpired(power);
    }
    nx_alt::Subscription::View panView() const { return probe.pan.view; }
    nx_alt::Subscription::View notifications(QcomGlink &link, bool requested, uint64_t queuedAt,
                                             unsigned refresh=0) {
        const uint64_t now = clockMs ? clockMs() : 0;
        if (!timed() || !clockMs || !pd.ready(now) || !probe.connected() || link.broken) {
            probe.pan.disconnect();
            return panView();
        }
        if (requested && now>=queuedAt && now-queuedAt<1000 &&
            !sensors.running() && !burst.view.running() && windowValid(link, now) &&
            !probe.connector.running() && !probe.input.running() && !probe.power.running() &&
            sample.serviceAge(now) < Sample::refreshMs - nx_alt::Subscription::timeoutMs) {
            if (!refresh) probe.pan.start(now);
            else if (!domains.running() && !sensorPd.active() && !sensorPd.deferred() &&
                     !probe.supplyChanged() && sensorLink(link,now) && router->hello_received &&
                     probe.connector.view.generation==refresh && probe.connector.view.fresh(now) &&
                     probe.input.view.fresh(now) && probe.input.view.sampled>probe.connector.view.sampled)
                probe.pan.refresh(now);
        }
        probe.servicePan(link, now);
        // Backpressure on PAN_EN means nothing entered the FIFO. Do not
        // carry an unsent enable into a later cable or battery round.
        // Once accepted, the enable receipt and all PAN_ACKs must drain.
        probe.pan.unsent();
        if (refresh && probe.pan.view.refreshBase && probe.pan.view.state==nx_alt::Subscription::Enabling) {
            // This is not a cable change. Retire both measurements now.
            probe.connector.invalidate();
            probe.input.invalidate();
        }
        return panView();
    }
    PowerSensors::View power(QcomGlink &link,unsigned requested) {
        auto &p=probe.power;
        const uint64_t now=clockMs?clockMs():0;
        if (!windowValid(link,now) || !sensorLink(link,now)) {
            p.offline();
            return p.view;
        }
        const auto &pan=probe.pan.view;
        const bool blocked=sensors.running() || burst.view.running() || probe.connector.running() ||
                           probe.input.running() || pan.state==nx_alt::Subscription::Enabling ||
                           pan.waiting || (pan.state==nx_alt::Subscription::Listening && pan.notices!=pan.confirmed);
        if (requested && (blocked || sample.serviceAge(now)>=Sample::refreshMs-PowerSensors::budgetMs ||
                          !p.start(requested,now))) p.queuedExpired(requested);
        if (blocked && p.running()) p.invalidate();
        probe.servicePower(link,now);
        if (p.view.phase==PowerSensors::View::Offline) p.view.phase=PowerSensors::View::Idle;
        return p.view;
    }
    UsbInput::View input(QcomGlink &link, bool requested) {
        auto &u = probe.input;
        const uint64_t now = clockMs ? clockMs() : 0;
        if (!windowValid(link, now)) {
            u.offline();
            return u.view;
        }
        if (requested && (sensors.running() || burst.view.running() || probe.connector.running() || probe.power.running() ||
                          sample.serviceAge(now) >= Sample::refreshMs - UsbInput::budgetMs ||
                          !u.start(now))) u.fail(UsbInput::Link);
        probe.serviceInput(link, now);
        if (!probe.connector.running() && u.view.phase == UsbInput::View::Offline)
            u.view.phase = UsbInput::View::Idle;
        return u.view;
    }
    // Called only on the ADSP worker, after poll(true). A GET and its
    // confirmation must fit strictly before the next battery refresh.
    nx_ucsi::View connector(QcomGlink &link, bool requested, uint64_t queuedAt,
                            bool enableNotifications=false, bool *lateBeforeStart=nullptr,
                            bool registerPort=false) {
        using namespace nx_ucsi;
        if (lateBeforeStart) *lateBeforeStart=false;
        auto &c = probe.connector;
        const uint64_t now = clockMs ? clockMs() : 0;
        const bool alone = connectorOnly();
        if ((enableNotifications || registerPort) && (alone || !requested)) {
            c.stop(nx_ucsi::Query::Link);
            return c.view;
        }
        if (alone && !checkConnectorLink(link, now)) return {};
        const bool changed = alone && probe.takeDiagnosticChange();
        if (!alone && (requested || c.running()) && (!sensorLink(link, now) || !router->hello_received)) {
            c.stop(nx_ucsi::Query::Link);
            return c.view;
        }
        if (!alone && !windowValid(link, now)) {
            // A scheduled HID battery round deliberately overlaps the
            // last completed port sample, never a wire transaction. Keep
            // its original deadlines only while the previous battery
            // reading and the physical attachment remain continuous.
            if (guardedRefresh && !requested && !c.running() && c.view.fresh(now) &&
                !probe.supplyChanged() && report.capacity>=0 && sensorLink(link,now) &&
                router->hello_received) return c.view;
            if ((c.running() || requested) && !c.expireUnsent()) c.stop(nx_ucsi::Query::Link);
            c.invalidate();
            return c.view.phase == View::Failed ? c.view : View{};
        }
        // The worker may have lost its last millisecond of headroom
        // after dropping the sysctl lock. Do not arm a late request.
        if (requested && (changed || now < queuedAt || now-queuedAt >= 1000 ||
                          (!alone && sample.serviceAge(now) >= Sample::refreshMs - nx_ucsi::Query::budgetMs))) {
            if (!changed && now>=queuedAt && now-queuedAt>=1000 && !c.running() &&
                c.view.phase!=View::Failed && lateBeforeStart) {
                // This generation never started. Keep the prior version
                // and generation for reporting, never its data role.
                c.invalidate();
                *lateBeforeStart=true;
            } else if (!c.expireUnsent()) c.stop(nx_ucsi::Query::Link);
        } else if (requested && (sensors.running() || burst.view.running() || probe.input.running() ||
                                 probe.power.running() || !c.start(now,enableNotifications,registerPort))) c.stop(nx_ucsi::Query::Link);
        probe.serviceConnector(link, now);
        if (c.view.phase == View::Offline) c.view.phase = View::Idle;
        return c.view;
    }
    // ADSP worker only, after verifying the active USB2 client and both
    // ACK queues. Never issue a GET from the consumer or sysctl thread.
    bool prepareRefresh() {
        const auto &pan=probe.pan.view;
        if (report.phase!=Sample::Complete || probe.phase!=Probe::Done ||
            probe.connector.running() || probe.input.running() || probe.power.running() ||
            sensors.running() || burst.view.running() || pan.state!=nx_alt::Subscription::Listening ||
            pan.error || pan.waiting || pan.notices!=pan.confirmed) return false;
        earlyRound=guardedRefresh=true;
        return true;
    }
    // Run on both sides of qcom_glink_poll. Only the second call may send.
    void poll(QcomGlink &link, bool after) {
        if (connectorOnly()) {
            checkConnectorLink(link, clockMs());
            return;
        }
        if (!timed()) return;
        if (link.broken || probe.phase == Probe::Stopped || router->data_hook != receive || router->data_hook_context != this ||
            router->service_hook != service || router->service_hook_context != this ||
            (pd.peerPort() && !router->hello_received)) pd.stop();
        report = sample.poll(clockMs(), pd, probe.connected(), probe, earlyRound);
        earlyRound=false;
        if (!timed() || report.phase==Sample::Complete) guardedRefresh=false;
        if (!after || !timed()) return;
        if (!pd.peerPort()) {
            ChargerPd::Packet packet{};
            // Both sampling modes require one identical PDR listener.
            if (pd.begin(*router, 2, 1, 1, clockMs(), packet)) send(packet);
        } else if (report.maySend) {
            probe.step(link);
        }
        report = sample.poll(clockMs(), pd, probe.connected(), probe);
    }

private:
    bool earlyRound=false,guardedRefresh=false;
    Probe probe{};
    ChargerPd pd{};
    Sample sample{};
    nx_qsh::Survey sensors{};
    nx_qsh::SensorDomain sensorPd{};
    nx_qsh::DomainCheck domains{};
    nx_qsh::Burst burst{};
    QcomQrtr *router = nullptr;
    Clock clockMs = nullptr;
    // Owner 32779 does not depend on a property reply from 32778.
    // Require the original live QRTR notifier and PMIC channel on both
    // sides of GLINK polling, including before the very first UCSI send.
    bool checkConnectorLink(const QcomGlink &link, uint64_t now) {
        if (router && router->hello_received && !link.broken && probe.connected() &&
            router->data_hook == receive && router->data_hook_context == this &&
            router->service_hook == service && router->service_hook_context == this &&
            sample.sameDomain(pd, now)) return true;
        probe.phase = Probe::Stopped;
        if (probe.connector.running()) probe.connector.stop(nx_ucsi::Query::Link);
        probe.connector.invalidate();
        return false;
    }
    bool sensorLink(const QcomGlink &link, uint64_t now) {
        return timed() && clockMs && router && !link.broken &&
               router->data_hook == receive && router->data_hook_context == this &&
               router->service_hook == service && router->service_hook_context == this &&
               pd.ready(now) && probe.connected() && probe.phase != Probe::Stopped;
    }
    bool sensorWindow(const QcomGlink &link, uint64_t now, bool running) const {
        static_assert(nx_qsh::Survey::budgetMs == nx_qsh::Burst::budgetMs, "SSC scheduling window");
        const auto &pan = probe.pan.view;
        return windowValid(link, now) && !probe.connector.running() && !probe.input.running() && !probe.power.running() &&
               pan.state != nx_alt::Subscription::Enabling && !pan.waiting &&
               (pan.state != nx_alt::Subscription::Listening || pan.notices == pan.confirmed) &&
               sample.serviceAge(now) < Sample::refreshMs - (running ? 0 : nx_qsh::Survey::budgetMs);
    }
    bool windowValid(const QcomGlink &link, uint64_t now) const {
        return probe.phase == Probe::Done && probe.connected() && !link.broken && clockMs &&
               sample.serviceAge(now)!=UINT64_MAX;
    }
    void send(const ChargerPd::Packet &packet) {
        if (qcom_qrtr_send_data(router, client, pd.peerNode(), pd.peerPort(), packet.data, packet.length))
            pd.stop();
    }
    static void receive(void *ctx, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from,
                        const uint8_t *data, uint32_t length) {
        auto &s = *static_cast<Session *>(ctx);
        if (s.router != q || !q->hello_received || !s.pd.peerPort()) return;
        if (nx_qsh::DomainCheck::owns(port)) {
            s.domains.receive(s.clockMs(),port,node,from,data,length);
            return;
        }
        if (port == s.sensorPd.localPort()) {
            s.sensorPd.receive(s.clockMs(),node,from,data,length);
            return;
        }
        if (port == s.sensors.localPort()) {
            s.sensors.receive(s.clockMs(), node, from, data, length);
            return;
        }
        if (nx_qsh::Burst::client(port,s.sensors.view.round)) {
            s.burst.receive(s.clockMs(), port, node, from, data, length);
            return;
        }
        if (port != client) return;
        ChargerPd::Packet ack{};
        if (s.pd.receive(s.clockMs(), node, from, data, length, ack) && ack.length) s.send(ack);
    }
    static void service(void *ctx, QcomQrtr *q, uint32_t id, uint32_t instance, uint32_t node,
                        uint32_t port, int added) {
        auto &s = *static_cast<Session *>(ctx);
        if (s.router != q || !s.pd.peerPort()) return;
        s.sensors.notice(id, instance, node, port, added);
        const bool same = node == s.pd.peerNode() && port == s.pd.peerPort();
        const bool matches = id == ChargerPd::service && instance == ChargerPd::instance;
        // A replacement on the same port, a second provider, BYE or DEL_SERVER
        // invalidates this sample even if discovery finishes again in one poll.
        if ((same && (!added || !matches)) || (!same && added && matches)) s.pd.stop();
    }
};
} // namespace nx_battery
