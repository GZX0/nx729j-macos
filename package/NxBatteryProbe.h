// SPDX-License-Identifier: BSD-2-Clause-Patent
// One round of GETs from the NX729J PMIC service. Only the ADSP thread accesses
// this object. Receiving a reply never queues a send from a GLINK callback.
#pragma once
#include "NxBatteryRead.h"
#include "NxAltNotify.h"
#include "NxUcsi.h"
#include "NxUsbInput.h"
#include "NxPowerSensors.h"
#include "QcomGlink.h"

namespace nx_battery {
// First withdrawal of the current port-0 PAN, for diagnosis only. Receive
// order is authoritative even for multiple frames at the same millisecond.
// Never replay a PAN or use this as evidence for the mux, role or power.
struct PanCause {
    enum Source : uint8_t { None, UsbChange, UsbFrame, PanFrame, UcsiBell,
                            UcsiRead, UcsiStatus, UcsiFrame, UcsiFailure };
    Source source = None;
    bool inFlight = false;
    int cc = -1;
    uint32_t delayMs = 0, generation = 0, cci = 0, status = 0, error = 0;
    const char *name() const {
        switch (source) {
            case UsbChange: return "usb-change";
            case UsbFrame: return "usb-frame";
            case PanFrame: return "pan-frame";
            case UcsiBell: return "ucsi-bell";
            case UcsiRead: return "ucsi-read";
            case UcsiStatus: return "ucsi-status";
            case UcsiFrame: return "ucsi-frame";
            case UcsiFailure: return "ucsi-failure";
            default: return "none";
        }
    }
};

struct Probe {
    enum Phase : unsigned { Off, Opening, NeedCapacity, WaitCapacity, NeedUsb, WaitUsb, Done, Stopped,
                            NeedDetail, WaitDetail, ConnectorOnly };
    Phase phase = Off;
    int capacity = -1, online = -1;
    int status = -1, voltageUv = INT32_MIN, currentUa = INT32_MIN, temperatureDeciC = INT32_MIN;
    bool connected() const { return channel && channel->up; }
    bool supplyChanged() const { return changed; }
    nx_alt::Sample alt{};
    PanCause cause{};
    nx_alt::Subscription pan{};
    nx_ucsi::Query connector{};
    UsbInput input{};
    PowerSensors power{};
    // Set only on the GLINK owner thread while both display and connector
    // leases are live. This never revives an old HPD for a new acquisition.
    unsigned streamEvent=0;
    uint64_t streamAt=0;

    // Independent GLINK owner. Service ACKs across battery refreshes but
    // do not start a subscription from a refresh or unsolicited traffic.
    void servicePan(QcomGlink &link, uint64_t now) {
        const bool active=pan.active();
        if (!periodic || !connected() || link.broken || phase == Stopped) {
            pan.disconnect();
        } else {
            pan.tick(now, [&](const uint8_t *msg, unsigned n) {
                return qcom_glink_send(&link, channel, msg, n);
            });
        }
        if (active && !pan.active() && alt.irqChain) invalidatePort();
    }

    void servicePower(QcomGlink &link, uint64_t now) {
        if (!periodic || phase!=Done || !connected() || link.broken || connector.running() || input.running()) {
            power.offline();
            return;
        }
        power.tick(now,[&](const uint8_t *msg,unsigned n) {
            return qcom_glink_send(&link,channel,msg,n);
        });
    }

    void serviceInput(QcomGlink &link, uint64_t now) {
        if (!periodic || phase != Done || !connected() || link.broken || connector.running()) {
            input.offline();
            return;
        }
        input.tick(now, [&](const uint8_t *msg, unsigned n) {
            return qcom_glink_send(&link, channel, msg, n);
        });
    }

    // Permanently retire the unnumbered battery GETs. The distinct
    // UCSI owner can still query a healthy charger_pd on this channel.
    // Never match a late property or publish any of the partial round.
    void abandonProperties() {
        phase = ConnectorOnly;
        capacity = online = status = -1;
        voltageUv = currentUa = temperatureDeciC = INT32_MIN;
    }
    bool takeDiagnosticChange() {
        if (phase != ConnectorOnly || !changed) return false;
        changed = false;
        return true;
    }

    // No conflicting requests, second channel, or sends from callbacks.
    void serviceConnector(QcomGlink &link, uint64_t now) {
        if (!periodic || (phase != Done && phase != ConnectorOnly) || !connected() || link.broken) {
            if (connector.running()) connector.stop(nx_ucsi::Query::Link);
            connector.invalidate();
            return;
        }
        const bool started = connector.running();
        connector.tick(now, [&](const uint8_t *msg, unsigned n) {
            return qcom_glink_send(&link, channel, msg, n);
        });
        if (started && connector.view.phase == nx_ucsi::View::Failed)
            withdrawAlt(nx_alt::Sample::Frame, PanCause::UcsiFailure, now, true);
    }

    bool start(QcomGlink &link, unsigned adsp, unsigned battery, uint64_t (*now)() = nullptr) {
        if (adsp != 2 || (battery != 1 && battery != 2) || phase != Off || link.broken) return false;
        periodic = battery == 2;
        altClock = now;
        const QcomGlinkClient client = {state, receive};
        channel = qcom_glink_channel(&link, "PMIC_RTR_ADSP_APPS", 1024, 4, storage, &client, this, 0);
        phase = channel ? Opening : Stopped;
        return channel != nullptr;
    }

    // Only a complete, acknowledged round is eligible for another GET.
    // PMIC replies carry the property ID but no transaction number.
    bool refresh() {
        if (!periodic || phase != Done || !connected()) return false;
        capacity = online = status = -1;
        voltageUv = currentUa = temperatureDeciC = INT32_MIN;
        phase = NeedCapacity;
        return true;
    }

    // Run after qcom_glink_poll. If there is no intent or room, defer to
    // the next doorbell. A missing reply never delays other GLINK clients.
    void step(QcomGlink &link) {
        if (!channel || phase == Done || phase == Stopped) return;
        if (link.broken) { phase = Stopped; return; }
        if (phase != NeedCapacity && phase != NeedUsb && phase != NeedDetail) return;
        const Query query = phase == NeedCapacity ? Query::Capacity : phase == NeedUsb ? Query::UsbOnline : detailQuery;
        uint8_t body[bytes];
        if (!request(query, body, sizeof body)) {
            phase = Stopped;
            return;
        }
        const int rc = qcom_glink_send(&link, channel, body, sizeof body);
        if (rc == QcomGlinkOk) {
            // Only a genuinely new six-GET sequence can clear the marker.
            // Never reset it on a deferred send or in a receive callback.
            if (phase == NeedCapacity) changed = false;
            phase = phase == NeedCapacity ? WaitCapacity : phase == NeedUsb ? WaitUsb : WaitDetail;
        }
        else if (rc != QcomGlinkAgain) phase = Stopped;
    }

private:
    void invalidatePort(uint32_t stableDpEdge=0) {
        input.invalidate();
        power.invalidate();
        connector.cableChanged(stableDpEdge);
        if (phase==ConnectorOnly) changed=true;
    }
    void withdrawAlt(nx_alt::Sample::Problem why, PanCause::Source source, uint64_t now,
                     bool inFlight, uint32_t cci=0, int cc=-1) {
        if (alt.events && alt.problem==nx_alt::Sample::None) {
            cause.source=source;
            cause.inFlight=inFlight;
            cause.delayMs=now>=alt.received && now-alt.received<UINT32_MAX ?
                          uint32_t(now-alt.received) : UINT32_MAX;
            cause.generation=connector.view.generation;
            cause.cci=cci;
            cause.cc=cc;
            if (source==PanCause::UcsiStatus) cause.status=connector.view.status;
            if (source==PanCause::UcsiFailure) cause.error=connector.view.error;
        }
        alt.withdraw(why);
    }
    uint64_t (*altClock)() = nullptr;
    bool periodic = false, changed = false;
    Query detailQuery = Query::Status;
    QcomGlinkChannel *channel = nullptr;
    uint8_t storage[4 * 1024] = {};
    static void state(void *context, QcomGlinkChannel *, int up) {
        Probe &self = *static_cast<Probe *>(context);
        if (!up) {
            self.phase = Stopped;
            self.alt.listening = false;
            self.pan.disconnect();
            if (self.connector.running()) self.connector.stop(nx_ucsi::Query::Link);
            self.connector.invalidate();
            self.input.offline();
            self.power.offline();
        } else if (self.phase == Opening) {
            self.phase = NeedCapacity;
            self.alt.listening = self.altClock != nullptr;
        }
    }
    static void receive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
        Probe &self = *static_cast<Probe *>(context);
        if (!data) return;
        if (self.altClock && self.phase != Stopped) {
            const auto now = self.altClock();
            const bool subscribed=self.pan.active();
            if (self.pan.response(data, length, now)) {
                // A retained GET is conditional on a healthy subscription.
                // A failed PAN ACK also retires the worker's cached role.
                if (subscribed && !self.pan.active() && self.alt.irqChain) self.invalidatePort();
                return;
            }
            using Notice = nx_ucsi::Query::Notice;
            using Alt = nx_alt::Sample;
            const bool outstanding = self.connector.running();
            Notice bell{};
            if (self.connector.receive(data, length, now, &bell)) {
                const auto &port = self.connector.view;
                // A GET can confirm a disconnect without a separate
                // notification. Only use the final, ACK-verified status.
                const bool stale=bell==Notice::External || bell==Notice::Malformed || bell==Notice::Connector ||
                                 port.invalidatesSupply(self.online);
                if (stale) self.changed=true;
                if (stale || bell!=Notice::None) {
                    self.input.invalidate();
                    self.power.invalidate();
                }
                if (bell==Notice::Malformed || port.phase==nx_ucsi::View::Failed ||
                    (!outstanding && bell==Notice::None))
                    self.withdrawAlt(Alt::Frame, port.phase==nx_ucsi::View::Failed ?
                                     PanCause::UcsiFailure : PanCause::UcsiFrame,now,outstanding);
                else if (bell==Notice::External || bell==Notice::Connector) {
                    // A well-formed late bell is external even when the last
                    // GET is complete. Its CCI is absent from the query trace.
                    const bool notification=length==24 && detail::le32(data+8)==0x13;
                    if (notification)
                        self.withdrawAlt(Alt::Change,PanCause::UcsiBell,now,outstanding,
                                         detail::le32(data+12),int(detail::le32(data+16)));
                    else self.withdrawAlt(Alt::Change,PanCause::UcsiRead,now,outstanding,port.trace.cci);
                } else if (outstanding && port.phase==nx_ucsi::View::Ready && !port.sameAttachment())
                    self.withdrawAlt(Alt::Change,PanCause::UcsiStatus,now,true,port.trace.cci);
                return;
            }
            // A new USB supply report can arrive independently of PAN
            // and UCSI, even during the regular battery GET sequence.
            if (length>=12 && detail::le32(data)==owner && detail::le32(data+8)==7)
                self.power.invalidate();
            if (length>=12 && detail::le32(data)==owner && detail::le32(data+8)==7 &&
                (length==12 || data[12]==0x32)) {
                self.changed=true;
                const bool valid=length==16 && detail::le32(data+4)==2;
                self.withdrawAlt(valid ? Alt::Change : Alt::Frame,
                                 valid ? PanCause::UsbChange : PanCause::UsbFrame,now,outstanding);
                self.input.invalidate();
                self.connector.cableChanged();
                return;
            }
            if (self.periodic && (self.input.receive(data, length, now) ||
                                  self.power.receive(data,length,now))) return;
            if (self.alt.listening && length>=4 && detail::le32(data)==nx_alt::Subscription::owner) {
                using Rx=nx_alt::PanRx;
                const auto kind=self.pan.view.rx.indication(data,length,now,self.pan.active());
                if (kind==Rx::Foreign || kind==Rx::Unknown) return;
                const auto previous=self.alt;
                if (kind==Rx::Port0 && self.alt.observe(data, length, now)) {
                    self.cause={};
                    // A display may assert HPD IRQ repeatedly with the
                    // same mux. Count and ACK each frame, but preserve the
                    // original GET timestamp and any in-flight transaction
                    // only across a fully acknowledged, uninterrupted run.
                    using Pan=nx_alt::Subscription;
                    const auto &p=self.pan.view;
                    const bool settled=self.phase!=ConnectorOnly && p.state==Pan::Listening &&
                        !p.error && !p.waiting && p.notices && p.notices==p.confirmed &&
                        p.notices==previous.events;
                    self.pan.observed(now);
                    const bool active=self.periodic && !self.changed && self.streamAt &&
                        now>=self.streamAt && now-self.streamAt<500;
                    if (settled && p.state==Pan::Listening && p.notices==self.alt.events &&
                        self.alt.carryDpIrq(previous,active?self.streamEvent:0)) return;
                    if (outstanding && settled && !self.changed && self.phase==Done && self.online==1 &&
                        p.state==Pan::Listening && p.notices==self.alt.events && self.alt.hpdEdge(previous)) {
                        self.invalidatePort(self.alt.events);
                        return;
                    }
                    // A port-0 PAN can be the first or only indication of
                    // a detach. HPD and DP lane changes alone say nothing
                    // about the power source. Do not disturb the ACK debt.
                    if (!self.alt.mux || self.alt.problem!=Alt::None ||
                        (previous.events && previous.problem==Alt::None &&
                         (!previous.mux || previous.orientation!=self.alt.orientation)))
                        self.changed=true;
                } else {
                    // A short owner frame or an unsupported legacy event
                    // cannot leave the old HPD, role or ACK target live.
                    self.changed=true;
                    self.withdrawAlt(Alt::Frame,PanCause::PanFrame,now,outstanding);
                    self.pan.malformed();
                }
                self.invalidatePort();
                return;
            }
        }
        uint32_t value = 0;
        if (self.phase == WaitCapacity && reply(Query::Capacity, data, length, &value)) {
            self.capacity = int(value);
            self.phase = NeedUsb;
        } else if (self.phase == WaitUsb && reply(Query::UsbOnline, data, length, &value)) {
            self.online = int(value);
            self.phase = self.periodic ? NeedDetail : Done;
            self.detailQuery = Query::Status;
        } else if (self.phase == WaitDetail && reply(self.detailQuery, data, length, &value)) {
            self.phase = NeedDetail;
            switch (self.detailQuery) {
                case Query::Status: self.status = int(value); self.detailQuery = Query::Voltage; break;
                case Query::Voltage: self.voltageUv = int(value); self.detailQuery = Query::Current; break;
                case Query::Current: self.currentUa = int32_t(value); self.detailQuery = Query::Temperature; break;
                case Query::Temperature: self.temperatureDeciC = int32_t(value); self.phase = Done; break;
                default: self.phase = Stopped; break;
            }
        }
    }
};
}  // namespace nx_battery
