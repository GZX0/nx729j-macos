// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-tested falling-edge and cooling logic. No IRQ registration, EGPIO
// takeover, power provider or production worker is installed by this file.
#pragma once
#include "NxFanSense.h"

namespace nx_fan {
// The producer serializes reads with the GPIO174 falling-edge source.
// Advance owner on any routing/ownership change, sleep, reset or clock
// discontinuity. clean means no read error, missed IRQ or pending overrun.
// A software poll of the pin is not an edge counter.
struct Counter {
    uint64_t owner=0, timeUs=0, edges=0;
    uint32_t cfg=0;
    bool clean=false;
    bool valid() const {
        return owner && timeUs && clean && configuration(cfg)==State::Ok;
    }
};

struct Capture {
    Counter first{},last{};
    // Use actual time, never a nominal timer duration. These are the
    // vendor (500 ms) and Linux (1 s) observation periods.
    TachWindow raw() const {
        if (!first.valid() || !last.valid() || first.owner!=last.owner ||
            first.cfg!=last.cfg || last.timeUs<=first.timeUs || last.edges<first.edges)
            return {};
        const auto dt=last.timeUs-first.timeUs, dn=last.edges-first.edges;
        if (dt<500000 || dt>1000000 || dn>=UINT32_MAX) return {};
        return {true,first.cfg,uint32_t(dn),uint32_t(dt),0,0};
    }
};

// A synchronous independent optical measurement bounds the mean RPM
// over the entire window. Include one pulse of phase uncertainty. Never
// infer the rate from the PWM grade or from the vendor's adjusted display.
struct Reference {
    Capture sample{};
    unsigned lowerRpm=0,upperRpm=0;
    unsigned distinguish(unsigned limit) const {
        const auto w=sample.raw();
        if (!w.complete || !lowerRpm || upperRpm<lowerRpm || upperRpm>limit ||
            limit>0x7fffffffu || w.fallingEdges<3) return 0;
        const uint64_t lower=uint64_t(w.fallingEdges-1)*60000000;
        const uint64_t upper=uint64_t(w.fallingEdges+1)*60000000;
        auto fits=[&](unsigned ppr) {
            const uint64_t scale=uint64_t(w.elapsedUs)*ppr;
            return lower<=scale*upperRpm && upper>=scale*lowerRpm;
        };
        const bool two=fits(2), three=fits(3);
        return two==three?0:two?2:3;
    }
};

class Calibration {
    uint64_t owner=0, after=0, floorEdges=0;
    uint32_t cfg=0;
    unsigned ppr=0,limit=0;
public:
    // Two non-overlapping windows on one uninterrupted route, with
    // distinct reference speeds. limit is a separately validated bound.
    static Calibration confirm(const Reference &a,const Reference &b,unsigned limit) {
        Calibration c{};
        const auto &x=a.sample.last, &y=b.sample.first;
        const auto p=a.distinguish(limit);
        if (!p || p!=b.distinguish(limit) || x.owner!=y.owner || x.cfg!=y.cfg ||
            x.timeUs>y.timeUs || x.edges>y.edges || (x.timeUs==y.timeUs && x.edges!=y.edges) ||
            !(a.upperRpm<b.lowerRpm || b.upperRpm<a.lowerRpm)) return c;
        c.owner=x.owner; c.cfg=x.cfg; c.ppr=p; c.limit=limit;
        c.after=b.sample.last.timeUs; c.floorEdges=b.sample.last.edges;
        return c;
    }
    unsigned pulses() const { return ppr; }
    bool matches(const Counter &now) const {
        return ppr && now.valid() && now.owner==owner && now.cfg==cfg && now.timeUs>=after &&
               now.edges>=floorEdges && (now.timeUs!=after || now.edges==floorEdges);
    }
    TachWindow measure(const Capture &sample) const {
        auto w=sample.raw();
        if (!w.complete || !matches(sample.first)) return {};
        w.calibratedPpr=ppr; w.maxRpm=limit;
        return w;
    }
};

// One worker owns the controller and counter. Feed a new direct TSENS1:1
// sample per tick. A group peak, stale snapshot or unknown tach must never
// drive the curve. A disabled fan may coast, but it must stop before a
// new vote is taken. No implicit power-cycle after loss of feedback.
class Cooling {
    Controller motor{};
    Counter prior{};
    Calibration calibration{};
    int lastRpm=-1;
public:
    enum Status { Waiting, Off, Running, Uncalibrated, Temperature, Lost, Stopped,
                  Speed, Driver, Outstanding, Retired };
    explicit Cooling(Calibration c):calibration(c) {}
    Cooling(const Cooling &)=delete;
    Cooling &operator=(const Cooling &)=delete;
    unsigned grade() const {return motor.grade;}
    int measuredRpm() const {return lastRpm;}
    bool retired() const {return motor.retired;}

    // A quiescing owner can restore the PWM on its own route. A lost
    // route permits only an independent release of the outstanding vote.
    template<class IO,class Power>
    Status close(const Counter &now,IO &io,Power &power) {
        lastRpm=-1;
        if (motor.retired) return motor.powered?Outstanding:Retired;
        const bool current=calibration.matches(now) && now.timeUs>=prior.timeUs &&
                           now.edges>=prior.edges && (now.timeUs!=prior.timeUs || now.edges==prior.edges);
        const auto rc=current?motor.apply(0,io,power):Controller::Changed;
        if (!motor.retired) motor.retire(rc,power);
        if (motor.powered) return Outstanding;
        return !current?Lost:rc==Controller::Off?Off:Driver;
    }

    template<class IO,class Power>
    Status tick(const Counter &now,int cpu0,uint64_t sampledUs,IO &io,Power &power) {
        if (motor.retired) return motor.powered?Outstanding:Retired;
        auto fault=[&](Status why) {
            lastRpm=-1;
            motor.retire(Controller::Changed,power);
            return motor.powered?Outstanding:why;
        };
        if (!calibration.pulses()) return Uncalibrated;
        if (!calibration.matches(now)) return fault(Lost);
        if (!prior.owner) { prior=now; return Waiting; }
        const auto window=calibration.measure({prior,now});
        if (!window.complete) return fault(Lost);
        const int next=Curve::next(cpu0,int(motor.grade));
        if (next<0 || sampledUs<=prior.timeUs || sampledUs>now.timeUs) return fault(Temperature);
        prior=now;
        lastRpm=window.rpm(now.cfg);
        if (motor.powered && !window.fallingEdges) return fault(Stopped);
        // The final one or two edges during coast-down are not a full
        // revolution. Keep waiting for a quiet window without a new vote.
        if (!motor.powered && window.fallingEdges && window.fallingEdges<window.calibratedPpr &&
            window.withinLimit(now.cfg)) return Waiting;
        if (window.fallingEdges && lastRpm<0) return fault(Speed);
        if (!motor.powered && window.fallingEdges) return Waiting;
        const auto rc=motor.apply(unsigned(next),io,power);
        if (rc==Controller::Off) return Off;
        if (rc==Controller::Set) return Running;
        if (!motor.retired) return fault(Driver);
        lastRpm=-1;
        return motor.powered?Outstanding:Driver;
    }
};
} // namespace nx_fan
