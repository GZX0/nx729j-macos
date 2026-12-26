// SPDX-License-Identifier: BSD-2-Clause-Patent
// One bounded sample on the ADSP thread. No I/O, waits or power publication.
#pragma once
#include "NxBatteryProbe.h"
#include "NxChargerPd.h"

namespace nx_battery {
struct Sample {
    enum Phase : unsigned { Off, Waiting, AskCapacity, AwaitCapacity, AskUsb, AwaitUsb,
                            Complete, CapacityOnly, Expired, Stopped };
    struct View {
        Phase phase;
        bool maySend;             // caller may run Probe::step once
        int capacity, usbOnline;  // -1 unknown. Online is not charging status.
    };
    static constexpr uint64_t discoveryMs = 15000, requestMs = 2000, validityMs = 30000;

    bool begin(unsigned adsp, unsigned battery, uint64_t now) {
        if (adsp != 2 || battery != 1 || phase != Off) return false;
        phase = Waiting;
        since = last = now;
        return true;
    }

    // Poll before and after GLINK processing, immediately after each allowed
    // Probe::step, and on a monotonic timer even if the link goes silent.
    // Pass the actual PMIC channel's up flag, false if the link is broken.
    // Consume this view only. The underlying one-shot Probe retains raw
    // values after disconnect and has no transaction ID to match late GETs.
    // A timeout cannot be retried safely on the same channel.
    View poll(uint64_t now, ChargerPd &pd, bool pmicUp, const Probe &probe) {
        if (phase == Off || phase == Stopped || phase == Expired) return view();
        const bool ready = pd.ready(now);
        if (now < last || pd.failed() || probe.phase == Probe::Stopped ||
            (phase != Waiting && (!pmicUp || !ready || pd.outages() != losses))) return stop();
        last = now;
        if (capacity >= 0 && now - captured >= validityMs) {
            phase = Expired;
            capacity = online = -1;
            return view();
        }
        if (phase == Waiting) {
            if (now - since >= discoveryMs || (probe.phase != Probe::Opening && probe.phase != Probe::NeedCapacity))
                return stop();
            if (!ready || !pmicUp || probe.phase != Probe::NeedCapacity) return view();
            losses = pd.outages();
            since = now;
            phase = AskCapacity;
        }
        if ((phase == AskCapacity || phase == AwaitCapacity) && now - since >= requestMs) return stop();
        if ((phase == AskUsb || phase == AwaitUsb) && now - since >= requestMs) phase = CapacityOnly;
        switch (phase) {
        case AskCapacity:
            if (probe.phase == Probe::WaitCapacity) phase = AwaitCapacity;
            else if (probe.phase != Probe::NeedCapacity) return stop();
            break;
        case AwaitCapacity:
            if (probe.phase == Probe::NeedUsb) {
                if (probe.capacity < 0 || probe.capacity > 100 || probe.online != -1) return stop();
                capacity = probe.capacity;
                captured = since = now;
                phase = AskUsb;
            } else if (probe.phase != Probe::WaitCapacity) return stop();
            break;
        case AskUsb:
            if (probe.phase == Probe::WaitUsb) phase = AwaitUsb;
            else if (probe.phase != Probe::NeedUsb) return stop();
            break;
        case AwaitUsb:
            if (probe.phase == Probe::Done) {
                if (probe.capacity != capacity || (probe.online != 0 && probe.online != 1)) return stop();
                online = probe.online;
                phase = Complete;
            } else if (probe.phase != Probe::WaitUsb) return stop();
            break;
        default: break;
        }
        return view();
    }

private:
    Phase phase = Off;
    int capacity = -1, online = -1;
    unsigned losses = 0;
    uint64_t last = 0, since = 0, captured = 0;
    View view() const { return {phase, phase == AskCapacity || phase == AskUsb, capacity, online}; }
    View stop() {
        phase = Stopped;
        capacity = online = -1;
        return view();
    }
};
} // namespace nx_battery
