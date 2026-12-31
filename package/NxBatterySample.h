// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded sampling on the ADSP thread. No I/O, waits or power publication.
#pragma once
#include "NxBatteryProbe.h"
#include "NxChargerPd.h"

namespace nx_battery {
struct Sample {
    enum Phase : unsigned { Off, Waiting, AskCapacity, AwaitCapacity, AskUsb, AwaitUsb,
                            Complete, CapacityOnly, Expired, Stopped, AskDetail, AwaitDetail };
    struct View {
        Phase phase = Off;
        bool maySend = false;          // caller may run Probe::step once
        int capacity = -1, usbOnline = -1;
        int status = -1, charging = -1; // Linux STATUS, -1 unavailable. STATUS=0 means unknown.
        uint64_t sampledMs = 0;         // time of the published capacity. Zero can be a valid clock reading.
        int voltageUv = INT32_MIN, currentUa = INT32_MIN, temperatureDeciC = INT32_MIN;
        uint64_t completedMs = 0;       // the refresh timer starts after the last GET
    };
    static constexpr uint64_t discoveryMs = 15000, requestMs = 2000, validityMs = 30000, refreshMs = 10000;

    // A cable notification withdraws all battery data immediately. Keep
    // the wire schedule private so an in-flight UCSI command can still
    // drain its reply/ACK without using a battery reading as a timer.
    uint64_t serviceAge(uint64_t now) const {
        if (phase!=Complete || published.status<0 || now<published.completedMs ||
            published.completedMs<published.sampledMs ||
            now-published.sampledMs>=validityMs) return UINT64_MAX;
        return now-published.completedMs;
    }
    bool sameDomain(ChargerPd &pd, uint64_t now) {
        if (now < last || !pd.ready(now) || pd.outages() != losses) return false;
        last = now;
        return true;
    }

    bool begin(unsigned adsp, unsigned battery, uint64_t now) {
        if (adsp != 2 || (battery != 1 && battery != 2) || phase != Off) return false;
        periodic = battery == 2;
        phase = Waiting;
        since = last = now;
        return true;
    }

    // An unreadable SMP2P entry breaks continuity. A periodic sampler
    // between rounds can wait for its next scheduled refresh. If any GET
    // was in progress, never mix its replies with a later round.
    View interrupted() {
        if (phase == Off || phase == Waiting || phase == Stopped || phase == Expired) return view();
        if (phase != Complete || !periodic) return stop();
        published = {};
        return view();
    }

    // Poll before and after GLINK processing, immediately after each allowed
    // Probe::step, and on a monotonic timer even if the link goes silent.
    // Pass the actual PMIC channel's up flag, false if the link is broken.
    // Consume this view only. The underlying Probe retains intermediate
    // values after disconnect and has no transaction ID to match late GETs.
    // A timeout cannot be retried safely on the same channel.
    View poll(uint64_t now, ChargerPd &pd, bool pmicUp, Probe &probe, bool early=false) {
        if (phase == Off || phase == Stopped || phase == Expired) return view();
        const bool ready = pd.ready(now);
        if (now < last || pd.failed() || probe.phase == Probe::Stopped ||
            (phase != Waiting && (!pmicUp || !ready || pd.outages() != losses))) return stop();
        last = now;
        if (periodic && probe.supplyChanged()) withdrawn=true;
        if ((published.capacity >= 0 && now - published.sampledMs >= validityMs) ||
            (phase == Complete && published.capacity < 0 && now - since >= validityMs)) {
            phase = Expired;
            published = {};
            return view();
        }
        if (periodic && phase == Complete &&
            (now - since >= refreshMs || (early && now - since >= 4700))) {
            if (!probe.refresh()) return stop();
            refreshed = true;
            checking = false;
            since = now;
            phase = AskCapacity;
        }
        if (phase == Waiting) {
            if (now - since >= discoveryMs || (probe.phase != Probe::Opening && probe.phase != Probe::NeedCapacity))
                return stop();
            if (!ready || !pmicUp || probe.phase != Probe::NeedCapacity) return view();
            losses = pd.outages();
            since = now;
            phase = AskCapacity;
        }
        if (now - since >= requestMs) {
            // Only an outstanding property timeout in the first round
            // qualifies. No other clients could have been started then.
            // A PDR/GLINK failure or gap must still terminate everything.
            // The GLINK callback can cross the deadline between the two
            // polls. Accept the matching send or response transition, but
            // discard any property received at or after the deadline.
            const auto issued = [&](Phase ask, Phase wait, Probe::Phase pending, Probe::Phase received) {
                return ((phase==ask || phase==wait) && probe.phase==pending) ||
                       (phase==wait && probe.phase==received);
            };
            if (periodic && !refreshed && !probe.supplyChanged() && now-since < validityMs &&
                (issued(AskCapacity, AwaitCapacity, Probe::WaitCapacity, Probe::NeedUsb) ||
                 issued(AskUsb, AwaitUsb, Probe::WaitUsb, Probe::NeedDetail) ||
                 issued(AskDetail, AwaitDetail, Probe::WaitDetail, Probe::NeedDetail) ||
                 (phase==AwaitDetail && probe.phase==Probe::Done))) {
                probe.abandonProperties();
                return stop();
            }
            if (phase == AskCapacity || phase == AwaitCapacity || phase == AskDetail || phase == AwaitDetail)
                return stop();
            if (phase == AskUsb || phase == AwaitUsb) {
                if (periodic) return stop();
                phase = CapacityOnly;
            }
        }
        switch (phase) {
        case AskCapacity:
            if (probe.phase == Probe::WaitCapacity) phase = AwaitCapacity;
            else if (probe.phase != Probe::NeedCapacity) return stop();
            break;
        case AwaitCapacity:
            if (probe.phase == Probe::NeedUsb) {
                if (probe.capacity < 0 || probe.capacity > 100 || probe.online != -1) return stop();
                captured = since = now;
                if (!periodic) {
                    published.capacity = probe.capacity;
                    published.sampledMs = now;
                }
                phase = AskUsb;
            } else if (probe.phase != Probe::WaitCapacity) return stop();
            break;
        case AskUsb:
            if (probe.phase == Probe::WaitUsb) phase = AwaitUsb;
            else if (probe.phase != Probe::NeedUsb) return stop();
            break;
        case AwaitUsb:
            if (probe.phase == (periodic ? Probe::NeedDetail : Probe::Done)) {
                if (probe.online != 0 && probe.online != 1) return stop();
                since = now;
                if (periodic) phase = AskDetail;
                else {
                    if (probe.capacity != published.capacity) return stop();
                    published.usbOnline = probe.online;
                    phase = Complete;
                }
            } else if (probe.phase != Probe::WaitUsb) return stop();
            break;
        case AskDetail:
            if (probe.phase == Probe::WaitDetail) phase = AwaitDetail;
            else if (probe.phase != Probe::NeedDetail) return stop();
            break;
        case AwaitDetail:
            if (probe.phase == Probe::NeedDetail) {
                since = now;
                phase = AskDetail;
            } else if (probe.phase == Probe::Done) {
                // The transport has no transaction ID. Finish the round
                // even if a USB change made its fields unusable. A new
                // request alone cannot make the withdrawn data fresh.
                if (probe.status < 0 || probe.status > 4 || probe.voltageUv <= 0 ||
                    probe.currentUa == INT32_MIN || probe.temperatureDeciC == INT32_MIN) return stop();
                if (checkTaper(probe, now)) {
                    // All six replies have drained. Keep the old reading
                    // and BOTH timestamps until a new complete set arrives.
                    // This must not grant any new connector transaction.
                    if (!probe.refresh()) return stop();
                    checking = true;
                    since = now;
                    phase = AskCapacity;
                    break;
                }
                withdrawn=probe.supplyChanged();
                lastAlt = probe.alt.events;
                lastPan = probe.pan.view.notices;
                published.capacity = probe.capacity;
                published.usbOnline = probe.online;
                published.status = probe.status;
                published.charging = probe.status == 0 ? -1 : int(probe.status == 1);
                published.voltageUv = probe.voltageUv;
                published.currentUa = probe.currentUa;
                published.temperatureDeciC = probe.temperatureDeciC;
                published.sampledMs = captured;
                published.completedMs = now;
                since = now;
                phase = Complete;
            } else if (probe.phase != Probe::WaitDetail) return stop();
            break;
        default: break;
        }
        return view();
    }

private:
    Phase phase = Off;
    bool periodic = false, withdrawn = false, refreshed = false, checking = false;
    View published{};
    unsigned losses = 0, lastAlt = 0, lastPan = 0;
    uint64_t last = 0, since = 0, captured = 0;
    // The NX729J monitor can report charging in STATUS and a small
    // discharge in CURRENT_NOW several GETs later, near full charge.
    // Re-read once, never change the sign or replay an unanswered GET.
    bool checkTaper(const Probe &p, uint64_t now) const {
        const auto &b = published;
        const auto &pan = p.pan.view;
        const auto nearFull = [](int soc, int uv, int temp) {
            return soc>=98 && soc<=100 && uv>=8400000 && uv<=9000000 &&
                   temp>=50 && temp<=420;
        };
        return periodic && refreshed && !checking && !withdrawn && !p.supplyChanged() &&
               !p.connector.running() && !p.input.running() && !p.power.running() &&
               (pan.state==nx_alt::Subscription::Off || pan.state==nx_alt::Subscription::Listening) &&
               !pan.error && !pan.waiting && pan.confirmed==pan.notices &&
               pan.notices==lastPan && lastPan!=UINT32_MAX &&
               p.alt.events==lastAlt && lastAlt!=UINT32_MAX &&
               b.completedMs>=b.sampledMs && now>=b.completedMs && now-b.sampledMs<validityMs &&
               b.usbOnline==1 && (b.status==1 || b.status==4) &&
               b.currentUa>=0 && b.currentUa<INT32_MAX &&
               nearFull(b.capacity,b.voltageUv,b.temperatureDeciC) &&
               p.online==1 && p.status==1 && p.currentUa>=-45000 && p.currentUa<=-1000 &&
               nearFull(p.capacity,p.voltageUv,p.temperatureDeciC);
    }
    View view() const {
        View result = withdrawn ? View{} : published;
        // Don't announce a completed sample or admit a UCSI request
        // while waiting to replace a withdrawn round.
        result.phase = phase == Complete && result.capacity < 0 ? Waiting : phase;
        result.maySend = phase == AskCapacity || phase == AskUsb || phase == AskDetail;
        return result;
    }
    View stop() {
        phase = Stopped;
        published = {};
        return view();
    }
};
} // namespace nx_battery
