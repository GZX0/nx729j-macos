// SPDX-License-Identifier: BSD-2-Clause-Patent
// Optional USB_VOLT_NOW / USB_CURR_NOW GETs on the existing PMIC channel.
// These two sequential observations cannot establish charging or a PD contract.
#pragma once
#include "NxBatteryRead.h"

namespace nx_battery {
struct UsbInput {
    static constexpr uint64_t budgetMs = 4000;
    enum Error : unsigned { Link = 1, Timeout, Protocol, Send };
    struct View {
        enum Phase : unsigned { Offline, Idle, Running, Ready, Expired, Failed };
        Phase phase = Offline;
        uint32_t generation = 0, error = 0;
        int32_t uv = 0, ua = 0;
        uint64_t sampled = 0;
        bool voltageFault = false; // revoke live USB2 before the current reply
        bool fresh(uint64_t now) const {
            return phase == Ready && now >= sampled && now - sampled < budgetMs;
        }
        const char *name(uint64_t now) const {
            switch (phase) {
                case Idle: return "idle";
                case Running: return "running";
                case Ready: return fresh(now) ? "ready" : "expired";
                case Failed: return "failed";
                case Expired: return "expired";
                default: return "offline";
            }
        }
    } view{};

    bool running() const { return view.phase == View::Running; }
    bool start(uint64_t now) {
        if (running() || view.phase == View::Failed || view.generation == UINT32_MAX) return false;
        view = {View::Running, view.generation + 1};
        since = last = now;
        property = Query::UsbVoltage;
        waiting = changed = false;
        return true;
    }
    void fail(Error why) { view = {View::Failed, view.generation, why}; }
    void offline() {
        if (running()) fail(Link);
        if (view.phase != View::Failed) view = {View::Offline, view.generation};
    }
    void invalidate() {
        // Drain an outstanding reply before allowing another manual request.
        if (running() && waiting) changed = true;
        else if (running() || view.phase == View::Ready) view = {View::Expired, view.generation};
    }
    template<class Submit>
    void tick(uint64_t now, Submit submit) {
        if (!active(now) || waiting) return;
        uint8_t packet[bytes];
        if (!request(property, packet, sizeof packet)) { fail(Protocol); return; }
        const int rc = submit(packet, sizeof packet);
        if (!rc) waiting = true;
        else if (rc != -1) fail(Send); // defer only when GLINK did not queue it
    }
    // Never consume USB_ONLINE (ID 0) from the six-property battery loop.
    bool receive(const uint8_t *p, uint32_t n, uint64_t now) {
        if (!p || n < 16 || detail::le32(p) != owner) return false;
        // We do not subscribe. If firmware does send a USB change, the
        // low byte of the notification names the supply (qcom_battmgr).
        if (n == 16 && detail::le32(p+8) == 7 && p[12] == 0x32) {
            invalidate();
            return true;
        }
        if (detail::le32(p+8) != 0x32) return false;
        const uint32_t id = detail::le32(p+12);
        if (id != 1 && id != 3) return false;
        if (!active(now)) {
            // Unexpected duplicate: this transport has no transaction IDs.
            if (view.phase != View::Failed) fail(Protocol);
            return true;
        }
        uint32_t value;
        if (!waiting || !reply(property, p, n, &value)) { fail(Protocol); return true; }
        waiting = false;
        if (changed) invalidate();
        else if (property == Query::UsbVoltage) {
            voltage = int32_t(value);
            view.voltageFault = voltage<4750000 || voltage>5250000;
            sampled = now; // age the pair from the earlier reply
            property = Query::UsbCurrent;
        } else {
            view = {View::Ready, view.generation, 0, voltage, int32_t(value), sampled};
        }
        return true;
    }
private:
    Query property = Query::UsbVoltage;
    bool waiting = false, changed = false;
    uint64_t since = 0, last = 0, sampled = 0;
    int32_t voltage = 0;
    bool active(uint64_t now) {
        if (!running()) return false;
        if (now < last || now - since >= budgetMs) { fail(Timeout); return false; }
        last = now;
        return true;
    }
};
} // namespace nx_battery
