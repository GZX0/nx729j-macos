// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J PMK8550 ADC5 Gen3 immediate reads. Host model only. No production
// write aperture, no interrupts, temperature controller or polling service.
#pragma once
#include "NxAdc.h"
#include "QcomAdc7Therm.h"

namespace nx_adc {
enum class Input : unsigned {
    Xo=0x044, Skin=0x144, Flash=0x145, Wlan=0x146,
    Pa1=0x147, RearTof=0x148, Usb=0x747, Wls=0x749,
    PmkDie=0x003, PmDie=0x103, PmBDie=0x703, PmBLiteDie=0x718,
    VscDie=0x203, VsdDie=0x303, VseDie=0x403, VsgDie=0x603, VeDie=0x503,
    PmVph=0x18e, PmBVph=0x78e, PmBVbatSnsQbg=0x78f
};
constexpr bool thermistor(Input input) {
    switch (input) {
        case Input::Xo: case Input::Skin: case Input::Flash: case Input::Wlan:
        case Input::Pa1: case Input::RearTof: case Input::Usb: case Input::Wls: return true;
        default: return false;
    }
}
constexpr bool die(Input input) {
    switch (input) {
        case Input::PmkDie: case Input::PmDie: case Input::PmBDie: case Input::PmBLiteDie:
        case Input::VscDie: case Input::VsdDie: case Input::VseDie:
        case Input::VsgDie: case Input::VeDie: return true;
        default: return false;
    }
}
constexpr bool voltage(Input input) {
    return input==Input::PmVph || input==Input::PmBVph || input==Input::PmBVbatSnsQbg;
}

// A17 qcom_vadc_scale_hw_calib_volt. Preserve the source and round at
// the ADC before undoing the 1:3 divider. Neither VPH rail nor VBAT_SNS_QBG
// is a verified whole-pack reading on this two-cell board.
struct Voltage {
    Input input{};
    unsigned microV=0;
    bool valid() const { return voltage(input) && microV!=0; }
};
constexpr Voltage convertVoltage(Input input,unsigned code) {
    if (!voltage(input) || !code || code>=0x8000) return {};
    return {input,unsigned(uint64_t(code)*1875000/28900)*3u};
}

struct Temperature {
    unsigned ohms=0;
    int32_t milliC=0;
    unsigned microV=0;
    bool valid() const { return bool(ohms)!=bool(microV); }
};
inline Temperature convert(unsigned code) {
    if (!code || code>=QCOM_ADC7_FULL) return {};
    const unsigned r=unsigned(uint64_t(code)*QCOM_ADC7_PULLUP/(QCOM_ADC7_FULL-code));
    if (r>unsigned(qcom_adc7_100k[0].r_ohm) || r<unsigned(qcom_adc7_100k[167].r_ohm)) return {};
    int32_t q=0;
    // The binary ADC7 table is Q10. Reject implausible readings instead
    // of accepting a clamped table endpoint as a real temperature.
    if (qcom_adc7_code_to_q10(uint16_t(code),&q) || q < -30*1024 || q > 110*1024) return {};
    return {r,(q*1000+(q<0?-512:512))/1024};
}

// qcom_vadc7_scale_hw_calib_die_temp on the NX729J vendor image. The 1:1
// inputs use absolute calibration, with 28900 codes per 1875000 microvolts.
// Only interpolate within the measured table. Saturation is not evidence
// of a valid junction temperature.
struct DiePoint { unsigned microV; int32_t milliC; };
constexpr DiePoint dieCurve[]={
    {857300,160000},{820100,140000},{782500,120000},{744600,100000},
    {706400,80000},{667900,60000},{629300,40000},{590500,20000},
    {551500,0},{512400,-20000},{473100,-40000},{433700,-60000}
};
inline Temperature interpolateDie(unsigned uv) {
    if (uv>dieCurve[0].microV) return {};
    for (unsigned i=1;i<sizeof(dieCurve)/sizeof(*dieCurve);++i) {
        const auto &hi=dieCurve[i-1], &lo=dieCurve[i];
        if (uv<lo.microV) continue;
        // Signed division in the stock driver truncates toward the hotter
        // endpoint. Starting from the lower point would lose one milli-C.
        const unsigned span=hi.microV-lo.microV;
        const int32_t delta=int32_t(uint64_t(hi.microV-uv)*unsigned(hi.milliC-lo.milliC)/span);
        return {0,hi.milliC-delta,uv};
    }
    return {};
}
inline Temperature convertDie(unsigned code) {
    if (!code || code>=0x8000) return {};
    return interpolateDie(unsigned(uint64_t(code)*1875000/28900));
}

struct Lease {
    uint64_t generation=0;
    Input input{};
    Snapshot initial{};
    bool exclusive=false,irqPairReserved=false,otherClientsStopped=false;
    bool observerHeld=false,configHeld=false,tmDisabled=false,awake=false;
    bool valid() const {
        return generation && (thermistor(input) || die(input) || voltage(input)) && initial.state==Snapshot::Ok &&
               initial.owner==7 && initial.subtype<255 && initial.bank[0].quiescent() &&
               initial.bank[1].quiescent() && exclusive && irqPairReserved &&
               otherClientsStopped && observerHeld && configHeld && tmDisabled && awake;
    }
};

struct Reading {
    enum Error : unsigned { Denied, Revoked, Io, Busy, Fault, Unexpected, Timeout,
                            Clock, Invalid, Changed, None };
    Error error=Denied;
    bool touched=false,retired=false;
    Temperature value{};
    Voltage sensed{};
    bool hasValue() const { return value.valid()!=sensed.valid(); }
    bool valid() const { return error==None && retired && touched && hasValue(); }
    bool ownerRequired() const { return touched && !retired; }
};

// The transport must fence every operation with the same live lease. Status
// must read the six non-clearing bytes on the specified page under that
// lease. Read/write are single bounded bulk operations on page 090 only.
// Failure after a possible write leaves recovery to the exclusive owner.
// No retry of a doorbell and no interrupt clear on an uncertain completion.
template<class IO>
Reading oneShot(IO &io,const Lease &lease) {
    using R=Reading;
    R r{};
    if (!lease.valid()) return r;
    const uint64_t key=lease.generation;
    const Input input=lease.input;
    const uint64_t begin=io.nowUs();
    uint64_t last=begin;
    // Hard total deadline in addition to a per-stage iteration cap.
    auto check=[&]() {
        if (!io.holds(key,input)) { r.error=R::Revoked; return false; }
        const uint64_t now=io.nowUs();
        if (now<last) { r.error=R::Clock; return false; }
        if (now-begin>60000) { r.error=R::Timeout; return false; }
        last=now;
        return true;
    };
    auto done=[&](bool ok) {
        if (!ok) { r.error=R::Io; return false; }
        return check();
    };
    auto pause=[&]() {
        if (!check()) return false;
        const auto then=last;
        if (!done(io.delayUs(key,100))) return false;
        if (last-then<100) { r.error=R::Clock; return false; }
        return true;
    };
    auto read=[&](unsigned reg,uint8_t *bytes,unsigned n) {
        return check() && done(io.read(key,page0,reg,bytes,n));
    };
    auto write=[&](unsigned reg,const uint8_t *bytes,unsigned n) {
        if (!check()) return false;
        r.touched=true;
        return done(io.write(key,page0,reg,bytes,n));
    };
    auto put=[&](unsigned reg,uint8_t value) { return write(reg,&value,1); };
    auto observe=[&](Status &a) {
        Status b{};
        if (!check() || !done(io.status(key,page1,b))) return false;
        if (!b.quiescent()) { r.error=R::Busy; return false; }
        if (!check() || !done(io.status(key,page0,a))) return false;
        if (a.status&0x80) { r.error=R::Fault; return false; }
        if (a.low || a.high || (a.eoc&~1u) || (a.status&0x7e) ||
            (a.hs!=0 && a.hs!=1 && a.hs!=0x80) || a.request>1) {
            r.error=R::Unexpected; return false;
        }
        return true;
    };
    auto idle=[&]() {
        Status a{};
        if (!observe(a)) return false;
        if (!a.quiescent()) { r.error=R::Busy; return false; }
        return true;
    };
    auto wait=[&](bool completion) {
        for (unsigned i=0;i<150;++i) {
            Status a{};
            if (!observe(a)) return false;
            if (completion ? a.hs==1 && !a.request && a.eoc==1 : a.quiescent()) return true;
            if (i+1<150 && !pause()) return false;
        }
        r.error=R::Timeout;
        return false;
    };
    // qcom-spmi-adc5-gen3.ko adc5_gen3_do_conversion selects SDAM0
    // for nonzero adc-tm-type, even when the threshold comparator is on
    // SDAM1. Immediate slot zero is separate from comparator allocation.
    uint8_t cfg[7]{};
    if (!idle() || !read(0x4f,cfg,7)) return r;
    if (cfg[1]) { r.error=R::Busy; return r; }
    for (auto byte:cfg) if (byte==255) { r.error=R::Unexpected; return r; }
    cfg[0]=uint8_t(unsigned(input)>>8);
    cfg[1]=0x80;
    cfg[2]=1;
    // None of these nodes overrides decimation. adc5_gen3_probe uses
    // index 2 (1360) when the DT property is absent. Calib is 1 or 2.
    const bool absolute=die(input) || voltage(input);
    cfg[3]=uint8_t((cfg[3]&0xc3)|(absolute?0x28:0x18));
    cfg[4]=uint8_t((cfg[4]&0x78)|0x80); // average enabled, 1 sample
    cfg[5]=uint8_t(unsigned(input));
    cfg[6]=uint8_t((cfg[6]&0xf0)|(absolute?0:2)); // 15 or 200 us
    if (!idle() || !write(0x4f,cfg,7)) return r;
    uint8_t verify[7]{};
    if (!read(0x4f,verify,7)) return r;
    for (unsigned i=0;i<7;++i) if (cfg[i]!=verify[i]) { r.error=R::Changed; return r; }
    if (!idle() || !put(0xe5,1) || !wait(true)) return r;
    uint8_t raw[2]{};
    if (!read(0x5c,raw,2)) return r;
    Status completed{};
    if (!observe(completed)) return r;
    if (completed.hs!=1 || completed.request || completed.eoc!=1) { r.error=R::Changed; return r; }
    // Only our own EOC0. After the clear request require two idle
    // observations separated by a poll and a disarmed slot.
    if (!put(0x4b,1) || !put(0x50,0) || !put(0xe5,1) || !wait(false) || !pause() ||
        !read(0x50,verify,1)) return r;
    if (verify[0]) { r.error=R::Changed; return r; }
    if (!idle()) return r;
    r.retired=true;
    const unsigned code=raw[0]|(unsigned(raw[1])<<8);
    if (voltage(input)) r.sensed=convertVoltage(input,code);
    else r.value=die(input)?convertDie(code):convert(code);
    r.error=r.hasValue()?R::None:R::Invalid;
    return r;
}
} // namespace nx_adc
