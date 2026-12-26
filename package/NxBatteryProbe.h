// SPDX-License-Identifier: BSD-2-Clause-Patent
// One snapshot from the NX729J PMIC service. Only the ADSP thread accesses
// this object. Receiving a reply never queues a send from a GLINK callback.
#pragma once
#include "NxBatteryRead.h"
#include "QcomGlink.h"

namespace nx_battery {
struct Probe {
    enum Phase : unsigned { Off, Opening, NeedCapacity, WaitCapacity, NeedUsb, WaitUsb, Done, Stopped };
    Phase phase = Off;
    int capacity = -1, online = -1;
    bool connected() const { return channel && channel->up; }

    bool start(QcomGlink &link, unsigned adsp, unsigned battery) {
        if (adsp != 2 || battery != 1 || phase != Off || link.broken) return false;
        const QcomGlinkClient client = {state, receive};
        channel = qcom_glink_channel(&link, "PMIC_RTR_ADSP_APPS", 1024, 4, storage, &client, this, 0);
        phase = channel ? Opening : Stopped;
        return channel != nullptr;
    }

    // Run after qcom_glink_poll. If there is no intent or room, defer to
    // the next doorbell. A missing reply never delays other GLINK clients.
    void step(QcomGlink &link) {
        if (!channel || phase == Done || phase == Stopped) return;
        if (link.broken) { phase = Stopped; return; }
        if (phase != NeedCapacity && phase != NeedUsb) return;
        const bool first = phase == NeedCapacity;
        uint8_t body[bytes];
        if (!request(first ? Query::Capacity : Query::UsbOnline, body, sizeof body)) {
            phase = Stopped;
            return;
        }
        const int rc = qcom_glink_send(&link, channel, body, sizeof body);
        if (rc == QcomGlinkOk) phase = first ? WaitCapacity : WaitUsb;
        else if (rc != QcomGlinkAgain) phase = Stopped;
    }

private:
    QcomGlinkChannel *channel = nullptr;
    uint8_t storage[4 * 1024] = {};
    static void state(void *context, QcomGlinkChannel *, int up) {
        Probe &self = *static_cast<Probe *>(context);
        if (!up) self.phase = Stopped;
        else if (up && self.phase == Opening) self.phase = NeedCapacity;
    }
    static void receive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
        Probe &self = *static_cast<Probe *>(context);
        uint32_t value = 0;
        if (self.phase == WaitCapacity && reply(Query::Capacity, data, length, &value)) {
            self.capacity = int(value);
            self.phase = NeedUsb;
        } else if (self.phase == WaitUsb && reply(Query::UsbOnline, data, length, &value)) {
            self.online = int(value);
            self.phase = Done;
        }
    }
};
}  // namespace nx_battery
