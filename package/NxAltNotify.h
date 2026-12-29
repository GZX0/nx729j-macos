// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550, PMIC_RTR_ADSP_APPS owner 32780, port 0. Linux 6.18.66
// drivers/soc/qcom/pmic_glink_altmode.c. A PAN_ACK confirms receipt of
// a notification, not completion of HPD, AUX, link training or scanout.
#pragma once
#include "NxAltMode.h"

namespace nx_alt {
struct Subscription {
    enum State : unsigned { Off, Enabling, Listening, Failed };
    enum Error : unsigned { None, Link, Deadline, Send, Reply, Overflow };
    struct View {
        State state = Off;
        Error error = None;
        unsigned notices = 0, confirmed = 0;
        bool waiting = false;
        const char *name() const {
            return state == Enabling ? "enabling" : state == Listening ? "listening" :
                   state == Failed ? "failed" : "off";
        }
    } view{};
    static constexpr unsigned owner = 32780, timeoutMs = 5000, capacity = 8;
    bool start(uint64_t now) {
        if (view.state != Off) return false;
        view.state = Enabling;
        since = last = now;
        return true;
    }
    bool active() const { return view.state == Enabling || view.state == Listening; }
    void disconnect() { if (active()) stop(Link); }
    // A corrupt port notification cannot earn an ACK. Retire the owner
    // rather than letting a later event pay an ambiguous ACK debt.
    void malformed() { if (active()) stop(Reply); }
    // Only for an exact port-0 notification accepted by Sample::observe.
    // Keep a count even for HPD low, safe mode and invalid mux assignments.
    // The peer can notify while the enable reply is still outstanding.
    void observed(uint64_t now) {
        if (!check(now) || (view.state == Enabling && !view.waiting)) return;
        if (view.notices == UINT32_MAX || view.notices - view.confirmed == capacity) {
            stop(Overflow);
            return;
        }
        arrivals[view.notices++ % capacity] = now;
    }
    // The reply has no transaction ID. A timeout, unsolicited response or
    // malformed reply retires this owner for the rest of this boot.
    bool response(const uint8_t *p, size_t n, uint64_t now) {
        if (!p || n < 12 || Sample::word(p) != owner || p[8] != 0x15) return false;
        if (view.state == Failed) return true;
        if (!active()) { stop(Reply); return true; }
        if (!check(now)) return true;
        if (!view.waiting || Sample::word(p+4) != 1 || Sample::word(p+8) != 0x15 ||
            !(n == 12 || (n == 16 && !Sample::word(p+12)))) {
            stop(Reply);
            return true;
        }
        view.waiting = false;
        if (view.state == Enabling) view.state = Listening;
        else ++view.confirmed;
        return true;
    }
    // Called after GLINK receive processing, never from a receive callback.
    // Backpressure means nothing was queued. Never repeat a queued request.
    template<class Submit>
    void tick(uint64_t now, Submit submit) {
        if (!check(now) || view.waiting) return;
        if (view.state == Listening && view.notices == view.confirmed) return;
        uint8_t packet[24] = {0x0c,0x80,0,0, 1,0,0,0, 0x15};
        packet[12] = view.state == Enabling ? 0x10 : 0x11; // PAN_EN(0), PAN_ACK(port 0)
        const int rc = submit(packet, unsigned(sizeof packet));
        if (!rc) view.waiting = true;
        else if (rc != -1) stop(Send);
    }
private:
    uint64_t since = 0, last = 0, arrivals[capacity]{};
    void stop(Error error) {
        view.state = Failed;
        view.waiting = false;
        view.error = error;
    }
    bool check(uint64_t now) {
        if (!active()) return false;
        if (now < last || (view.state == Enabling && now - since >= timeoutMs) ||
            (view.notices != view.confirmed && now - arrivals[view.confirmed % capacity] >= timeoutMs)) {
            stop(Deadline);
            return false;
        }
        last = now;
        return true;
    }
};
} // namespace nx_alt
