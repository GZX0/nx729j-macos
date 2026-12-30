// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J soc_fan.ko fan_level_set and Linux 6.18.66 leds-qcom-lpg.c.
// PM8550 SID 1, LPG3 at 0xeb00. The register values describe the timer,
// never the voltage, mechanical speed or effective air flow.
#pragma once
#include <stdint.h>

namespace nx_fan {
constexpr unsigned periodRequestNs=40000, settleMs=10, supplyUv=3312000;
// Linux NX729J fcd37871: cpu0-thermal (TSENS1 sensor 1), NOT the
// hottest CPU, requests 0,51,102,153,204,255. Thermal core crosses
// upward at >= trip and downward strictly below trip - hysteresis.
// Temperatures are tenths of a degree C in the NX telemetry ABI.
struct Curve {
    static constexpr int trips[] = {480,580,680,780,850};
    static constexpr int hysteresis=30;
    static constexpr int next(int cpu0,int previous) {
        if (previous<0 || previous>5 || cpu0 < -400 || cpu0>1500) return -1;
        int level=previous;
        while (level<5 && cpu0>=trips[level]) ++level;
        while (level && cpu0<trips[level-1]-hysteresis) --level;
        return level;
    }
    // An isolated temperature sample has no trustworthy previous duty.
    // Give both bounds instead of claiming the motor is running.
    struct Range {int low,high;};
    static constexpr Range preview(int cpu0) {return {next(cpu0,0),next(cpu0,5)};}
};

struct Program {
    uint8_t clock=0, divider=0;
    uint16_t ticks=0;
    uint32_t periodNs=0;
    constexpr explicit operator bool() const {return periodNs!=0;}
};
// Linux lpg_calc_freq searches in resolution/clock/divisor order and
// takes the longest period no longer than requested. Encode only the two
// supported answers here. Tests search the full space independently.
// 0x130b: 19.2 MHz, 6 bits, pre-div 3, M=2. 0x130c: 76.8 MHz,
// 10 bits, pre-div 3, M=0. Duty is floor(requested ns * rate/divisor).
constexpr Program program(unsigned kind,unsigned grade) {
    if (grade>5 || (kind!=0x130b && kind!=0x130c)) return {};
    const bool high=kind==0x130c;
    const unsigned freq=high ? 76800000u : 19200000u;
    const unsigned scale=high ? 3u : 12u;
    const unsigned top=high ? 1023u : 63u;
    const uint64_t denom=uint64_t(scale)*1000000000u;
    const unsigned ticks=unsigned(uint64_t(periodRequestNs/5)*grade*freq/denom);
    return {uint8_t(high ? 0x24 : 3),uint8_t(high ? 0x20 : 0x22),
            uint16_t(ticks>top ? top : ticks),uint32_t((denom*top+freq-1)/freq)};
}
constexpr int configuredGrade(unsigned kind,unsigned clock,unsigned divider,unsigned ticks) {
    for (unsigned i=0;i<=5;++i) {
        const auto p=program(kind,i);
        if (p && clock==p.clock && divider==p.divider && ticks==p.ticks) return int(i);
    }
    return -1;
}

// Kernel worker owns this session for its lifetime. The only supply
// operation allowed is an exclusive, already-approved fixed-voltage vote.
// Never program the voltage here. On a shared/unknown rail, fail *before*
// any enable, timing or pin change. No implicit power cycling on faults.
struct Controller {
    enum Result : uint8_t { Set, Off, Unsupported, Busy, Changed, Rail, Io, Verify, Retired };
    enum class Supply : uint8_t { Unknown, Shared, Dedicated3312 };
    bool retired=false, powered=false;
    unsigned grade=0, kind=0;
    uint8_t savedEnable=0, savedType=0;

    // Never write LPG3 to recover an ambiguous transaction or a revoked
    // lease. A failed release leaves an outstanding vote for the owner.
    template<class Power>
    Result retire(Result why,Power &power) {
        if (retired) return Retired;
        retired=true;
        grade=0;
        if (powered && power.drop()) powered=false;
        return powered ? Rail : why;
    }

    // io.read/put are bounded to LPG3, pair writes both duty bytes in
    // one transfer. io.current checks board, EE0, APID and GPIO9 ownership;
    // once a transaction fails the caller must not reuse this SPMI channel.
    // power.drop() is independent of EE0 and drops only our vote.
    template<class IO, class Power>
    Result apply(unsigned next,IO &io,Power &power) {
        if (retired) return Retired;
        if (next>5) return Unsupported;
        if (!powered && !next) return Off;
        auto stop=[&](Result why) { return retire(why,power); };
        if (power.line()!=Supply::Dedicated3312) return powered ? stop(Rail) : Rail;
        if (!io.current()) return powered ? stop(Changed) : Busy;
        bool healthy=true;
        auto valid=[&]() {
            healthy=healthy && io.current() && power.line()==Supply::Dedicated3312 &&
                    (!powered || power.at(supplyUv));
            return healthy;
        };
        auto get=[&](unsigned offset,uint8_t &v) {
            return valid() && io.read(offset,v) && valid();
        };
        auto put=[&](unsigned offset,unsigned v) {
            return valid() && io.write(offset,uint8_t(v)) && valid();
        };
        auto pair=[&](unsigned v) {
            return valid() && io.pair(0x44,uint16_t(v)) && valid();
        };
        uint8_t type=0,sub=0,ctrl=0,flags=0;
        if (!get(4,type) || !get(5,sub)) return stop(Io);
        const unsigned id=(unsigned(type)<<8)|sub;
        if (!program(id,next)) return powered ? stop(Changed) : Unsupported;
        if (!get(0x46,ctrl) || !get(0x43,flags)) return stop(Io);
        // lpg_apply_control always sets BUFFER_TRISTATE along with
        // SRC_PWM and OUTPUT. 9def95e starts at 0x00, so copying bit 5
        // from the disabled word would program 0x84 instead of 0xa4.
        constexpr uint8_t enabled=0x80u|0x20u|0x04u;
        constexpr uint8_t glitchMask=0x20u;
        if (!powered) {
            if ((ctrl & ~0x24u) || (flags & ~0x20u)) return Busy;
            savedEnable=ctrl;
            savedType=flags;
            kind=id;
        } else if (kind!=id || ctrl!=enabled || flags!=0 ||
                   !power.at(supplyUv)) return stop(Changed);
        auto verify=[&](unsigned level) {
            const auto expected=program(id,level);
            uint8_t c=0,d=0,lo=0,hi=0,mode=0,last=0;
            if (!get(0x41,c) || !get(0x42,d) || !get(0x44,lo) || !get(0x45,hi) ||
                !get(0x43,mode) || !get(0x46,last)) return Io;
            if (c!=expected.clock || d!=expected.divider ||
                (lo|(unsigned(hi)<<8))!=expected.ticks || mode!=0 ||
                last!=enabled || !power.at(supplyUv)) return Verify;
            return Set;
        };
        if (powered) {
            const auto rc=verify(grade);
            if (rc!=Set) return stop(rc);
            if (grade==next) return Set;
        }
        if (!next) {
            // The vendor turns AVDD off before disabling the PWM.
            if (!power.drop()) {retired=true; return Rail;}
            powered=false;
            grade=0;
            if (!put(0x46,savedEnable) || !put(0x47,1) || !get(0x46,ctrl)) return stop(Io);
            if (ctrl!=savedEnable) return stop(Verify);
            if (savedType) {
                if (!put(0x43,savedType) || !get(0x43,flags)) return stop(Io);
                if (flags!=savedType) return stop(Verify);
            }
            return Off;
        }
        if (!powered) {
            // take() must either return an owned enable vote or leave
            // no vote. A prior owner cannot be silently taken over.
            if (!valid()) return stop(Changed);
            if (!power.take(supplyUv)) return stop(Rail);
            powered=true;
            if (!io.current() || power.line()!=Supply::Dedicated3312) return stop(Changed);
            power.waitMs(settleMs);
            if (power.line()!=Supply::Dedicated3312 || !power.at(supplyUv)) return stop(Rail);
            // An ownership check alone cannot validate the peripheral
            // identity or the idle state across the power-up delay.
            if (!get(4,type) || !get(5,sub) || !get(0x46,ctrl) || !get(0x43,flags)) return stop(Io);
            if (((unsigned(type)<<8)|sub)!=kind || ctrl!=savedEnable || flags!=savedType)
                return stop(Changed);
        }
        const auto p=program(kind,next);
        // LPG glitch suppression while changing frequency. Rewrite PWM
        // once after enabling, per the Linux lpg_apply_control erratum.
        if (!put(0x43,glitchMask) || !get(0x43,flags)) return stop(Io);
        if (flags!=glitchMask) return stop(Verify);
        if (!put(0x41,p.clock) || !put(0x42,p.divider) ||
            !pair(p.ticks) || !put(0x46,enabled) || !pair(p.ticks) || !put(0x47,1) ||
            !put(0x43,0)) return stop(Io);
        const auto rc=verify(next);
        if (rc!=Set) return stop(rc);
        grade=next;
        return Set;
    }
};
} // namespace nx_fan
