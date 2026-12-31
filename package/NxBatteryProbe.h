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
struct Probe {
    enum Phase : unsigned { Off, Opening, NeedCapacity, WaitCapacity, NeedUsb, WaitUsb, Done, Stopped,
                            NeedDetail, WaitDetail, ConnectorOnly };
    Phase phase = Off;
    int capacity = -1, online = -1;
    int status = -1, voltageUv = INT32_MIN, currentUa = INT32_MIN, temperatureDeciC = INT32_MIN;
    bool connected() const { return channel && channel->up; }
    bool supplyChanged() const { return changed; }
    nx_alt::Sample alt{};
    nx_alt::Subscription pan{};
    nx_ucsi::Query connector{};
    UsbInput input{};
    PowerSensors power{};

    // Independent GLINK owner. Service ACKs across battery refreshes but
    // do not start a subscription from a refresh or unsolicited traffic.
    void servicePan(QcomGlink &link, uint64_t now) {
        if (!periodic || !connected() || link.broken || phase == Stopped) {
            pan.disconnect();
            return;
        }
        pan.tick(now, [&](const uint8_t *msg, unsigned n) {
            return qcom_glink_send(&link, channel, msg, n);
        });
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
            alt.withdraw(nx_alt::Sample::Frame);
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
            if (self.pan.response(data, length, now)) return;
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
                    self.alt.withdraw(Alt::Frame);
                else if (bell==Notice::External || bell==Notice::Connector ||
                         (port.phase==nx_ucsi::View::Ready && !port.sameAttachment()))
                    self.alt.withdraw(Alt::Change);
                return;
            }
            // A new USB supply report can arrive independently of PAN
            // and UCSI, even during the regular battery GET sequence.
            if (length>=12 && detail::le32(data)==owner && detail::le32(data+8)==7)
                self.power.invalidate();
            if (length>=12 && detail::le32(data)==owner && detail::le32(data+8)==7 &&
                (length==12 || data[12]==0x32)) {
                self.changed=true;
                self.alt.withdraw(length==16 && detail::le32(data+4)==2 ? Alt::Change : Alt::Frame);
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
                self.input.invalidate();
                self.power.invalidate();
                self.connector.cableChanged();
                if (self.phase==ConnectorOnly) self.changed=true;
                const auto previous=self.alt;
                if (kind==Rx::Port0 && self.alt.observe(data, length, now)) {
                    // A port-0 PAN can be the first or only indication of
                    // a detach. HPD and DP lane changes alone say nothing
                    // about the power source. Do not disturb the ACK debt.
                    if (!self.alt.mux || self.alt.problem!=Alt::None ||
                        (previous.events && previous.problem==Alt::None &&
                         (!previous.mux || previous.orientation!=self.alt.orientation)))
                        self.changed=true;
                    self.pan.observed(now);
                } else {
                    // A short owner frame or an unsupported legacy event
                    // cannot leave the old HPD, role or ACK target live.
                    self.changed=true;
                    self.alt.withdraw(Alt::Frame);
                    self.pan.malformed();
                }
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
