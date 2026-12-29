// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J: decode one physical SSC sensor in the device frame. No floating
// point instructions, raw GPIO, register writes or hidden display actions.
#pragma once
#include "NxSensors.h"

namespace nx_qsh {
// Round binary32 * 1000 to nearest integer, ties away from zero. In
// particular, never convert NaN/Inf or saturate overflow to a plausible
// lux value. Keep signs on vector data. Magnitudes over INT32_MAX fail.
inline bool milli(uint32_t bits,int32_t &out) {
    const unsigned exponent=(bits>>23)&255;
    if (exponent>=149) return false;
    if (exponent<106) { out=0; return true; }
    const uint64_t numerator=uint64_t(0x800000u|(bits&0x7fffffu))*1000;
    const unsigned shift=150-exponent;
    const uint64_t v=(numerator+(uint64_t(1)<<(shift-1)))>>shift;
    if (v>INT32_MAX) return false;
    out=bits>>31 ? -int32_t(v) : int32_t(v);
    return true;
}
struct Reading {
    unsigned kind=Count, accuracy=0;
    uint64_t ticks=0;
    // 0/1 for proximity, otherwise thousandths of the SSC value.
    int32_t xyz[3]{};
    static bool parse(const Event &e,unsigned which,Reading &result) {
        result={};
        if (which>=Count || !e.ticks || !e.length || !e.payload ||
            e.id!=(which==Proximity ? 769u : QSH_MSGID_STD_SENSOR_EVENT)) return false;
        Reading next{};
        next.kind=which;
        next.ticks=e.ticks;
        Fields f{};
        f.reset(e.payload,e.length);
        uint32_t raw[3]{};
        unsigned count=0;
        bool adc=false;
        while (f.next()) {
            if (f.id==(which==Proximity ? 3u : 2u)) {
                uint64_t status=0;
                // 0 is explicitly UNRELIABLE. No quality field is not
                // permission to drive a display or a posture decision.
                if (next.accuracy || !f.number(status) || status<1 || status>3) return false;
                next.accuracy=unsigned(status);
            } else if (which==Proximity && f.id==1) {
                uint64_t nearFar=0;
                if (count || !f.number(nearFar) || nearFar>1) return false;
                next.xyz[0]=int32_t(nearFar);
                ++count;
            } else if (which==Proximity && f.id==2) {
                uint64_t unused=0;
                if (adc || !f.number(unused) || unused>UINT32_MAX) return false;
                adc=true; // discard the raw ADC value
            } else if (f.id==1 && f.wire==QSHPB_WT_LEN) {
                const uint8_t *p=nullptr;
                size_t n=0;
                if (!f.bytes(p,n) || !n || n%4 || n/4>3-count) return false;
                for (size_t i=0;i<n;i+=4) raw[count++]=qsh_rd32(p+i);
            } else if (f.id==1) {
                if (count>=3 || !f.word(raw[count])) return false;
                ++count;
            } else if (!f.skip()) return false;
        }
        if (!f.done() || !next.accuracy || !count) return false;
        if (which==Proximity) {
            // NX sns_proximity_event requires event_type, raw ADC and
            // status even when FAR or the raw value happens to be zero.
            if (count!=1 || !adc) return false;
        } else if (which==Light || which==Pressure) {
            // ambient_light may include a second, raw channel. Never
            // apply the RGB layout or coefficients from another panel.
            if (count>(which==Light?2u:1u) || ((raw[0]>>31) && (raw[0]<<1)) ||
                !milli(raw[0],next.xyz[0]) || (count==2 && (raw[1]&0x7f800000u)==0x7f800000u))
                return false;
            if (which==Light ? next.xyz[0]>250000000 : (next.xyz[0]<100000 || next.xyz[0]>1300000))
                return false;
        } else {
            if (count!=3) return false;
            // Conservative input sanity limits. Not the sensor's nominal
            // ranges or calibration. Do not reapply the MTP axis map here.
            const int32_t limit=which==Accel?327680:which==Gyro?80000:8000000;
            for (unsigned k=0;k<3;++k)
                if (!milli(raw[k],next.xyz[k]) || next.xyz[k]<-limit || next.xyz[k]>limit) return false;
        }
        result=next;
        return true;
    }
};

// Report which device axis points up while almost stationary. No panel
// rotation. Use a gravity window and a neutral zone between axes. Require
// three consecutive consistent readings spanning 120..2500 ms.
struct Posture {
    enum Axis : unsigned { Unknown, XPositive, XNegative, YPositive, YNegative, ZPositive, ZNegative };
    Axis candidate=Unknown, stable=Unknown;
    unsigned hits=0;
    uint64_t start=0, last=0;
    static const char *name(Axis a) {
        switch (a) {
            case XPositive:return "+x";
            case XNegative:return "-x";
            case YPositive:return "+y";
            case YNegative:return "-y";
            case ZPositive:return "+z";
            case ZNegative:return "-z";
            default:return "na";
        }
    }
    static Axis classify(const Reading &r) {
        if (r.kind!=Accel || r.accuracy<2) return Unknown;
        int64_t total=0;
        Axis axis=Unknown;
        for (unsigned i=0;i<3;++i) {
            const int64_t x=r.xyz[i];
            if (x>12000 || x< -12000) return Unknown;
            total+=x*x;
            if (x>=8200 || x<=-8200) axis=Axis(1u+2*i+unsigned(x<0));
            else if (x>3900 || x< -3900) return Unknown;
        }
        return total>=8500*8500 && total<=11100*11100 ? axis : Unknown;
    }
    void add(const Reading &r) {
        constexpr uint64_t khz=19200; // SSC clock ticks per ms
        const auto next=classify(r);
        if (next==Unknown || (hits && r.ticks<=last)) { *this={}; return; }
        if (next!=candidate || r.ticks-start>2500*khz || r.ticks-last>1200*khz) {
            start=r.ticks;
            candidate=next;
            hits=0;
            stable=Unknown;
        }
        last=r.ticks;
        if (++hits>=3 && last-start>=120*khz) stable=next;
    }
};

// Optional physical configuration, not a measurement. A shared sensor
// can run faster than requested. Withdraw a low-rate trial in that case.
// Check the frequency in IEEE-754 bit order, without touching the FPU.
struct PhysicalConfig {
    bool reported=false;
    uint32_t rate=0;
    static bool finiteBits(uint32_t value) { return (value&0x7f800000u)!=0x7f800000u; }
    // A17 libsnsapi.so serializes field 3 as repeated float. Also
    // accept its protobuf packed representation. The report length
    // bounds the loop. Do not infer a measurement from a range.
    static bool range(Fields &f) {
        if (f.wire==QSHPB_WT_I32) {
            uint32_t v=0;
            return f.word(v) && finiteBits(v);
        }
        const uint8_t *bytes=nullptr;
        size_t n=0;
        if (!f.bytes(bytes,n) || (n&3u)) return false;
        for (size_t i=0;i<n;i+=4)
            if (!finiteBits(qsh_rd32(bytes+i))) return false;
        return true;
    }
    bool parse(const Event &e,const Target &target) {
        if (e.id!=768 || !e.ticks || (!e.payload && e.length) || e.length>maxPayload) return false;
        Fields f{};
        f.reset(e.payload,e.length);
        unsigned seen=0;
        uint32_t value=0;
        while (f.next()) {
            if (f.id>10) { if (!f.skip()) return false; continue; }
            if (f.id==3) { if (!range(f)) return false; continue; }
            const unsigned bit=1u<<f.id;
            if (seen&bit) return false;
            seen|=bit;
            uint64_t integer=0;
            uint32_t word=0;
            switch (f.id) {
                case 1:
                    if (!f.word(value) || value>0x41700000u ||
                        (target.rate && value<0x3f800000u) || (reported && value!=rate)) return false;
                    break;
                case 2: case 6: case 9:
                    if (!f.number(integer) || integer>UINT32_MAX) return false;
                    break;
                case 4:
                    if (!f.word(word) || !finiteBits(word)) return false;
                    break;
                case 5:
                    if (f.wire!=QSHPB_WT_LEN || !f.skip()) return false;
                    break;
                case 7: case 8:
                    if (!f.number(integer) || integer>1) return false;
                    break;
                case 10:
                    if (!f.number(integer)) return false;
                    break;
                default: return false;
            }
        }
        if (!f.done()) return false;
        if (seen&(1u<<1)) { reported=true; rate=value; }
        return true; // no rate is different from an explicit zero
    }
};

// A complete report must refer to one selected SUID. Decode into a copy
// and commit only after the trailing fields and event list pass validation.
struct Samples {
    Reading last{};
    Posture posture{};
    PhysicalConfig config{};
    unsigned count=0;
    uint64_t received=0, firstTicks=0;
    bool append(const Message &message,const Target &target,uint64_t now) {
        if (!target.validProfile() || (count && (target.kind!=last.kind || now<received))) return false;
        auto next=*this;
        const bool ok=events(message,target.suid,[&](const Event &e) {
            if (e.id==768) return next.config.parse(e,target);
            Reading r{};
            if (next.count>=64 || !Reading::parse(e,target.kind,r) || r.ticks<=next.last.ticks) return false;
            if (!next.count) next.firstTicks=r.ticks;
            if (r.ticks-next.firstTicks>3*19200000u) return false;
            if (r.kind==Accel) next.posture.add(r);
            next.last=r;
            next.received=now;
            ++next.count;
            return true;
        });
        if (ok) *this=next;
        return ok;
    }
};
} // namespace nx_qsh
