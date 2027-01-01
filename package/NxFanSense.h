// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J fan tachometer. One input level cannot establish rotation or speed.
// Optional separate PM8550 LPG3 observer. No IRQ, pin or power changes.
#pragma once
#include <stdint.h>
#include "NxFanPwm.h"
#if defined(NX729J_WCN) && NX729J_WCN
#include "NxUsbObserver.h"
#include "NxUsbSense.h"
#endif
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#endif

namespace nx_fan {
// Kalama pinctrl@f000000 + kalama_groups[174].ctl_reg. IO is at +4.
constexpr uint64_t tachAddress = 0x0f000000ULL + 0x1ae000;
constexpr uint32_t expected = 0x1c3;  // GPIO input, pull-up, 16 mA drive setting

// Optional existing observations of PM8550 LPG3. The producer must have
// verified the peripheral identity, APID and both reads. No SPMI access here.
struct Pwm {
    bool valid = false;
    unsigned ppid = 0, offset = 0, before = 0, after = 0;
    int enabled() const {
        if (!valid || ppid != 0x1eb || offset != 0x46 || before != after ||
            (before & ~0xa6u) || (before & 6u) == 6u) return -1;
        return (before >> 7) & 1u;  // LPG output only, irrespective of fan supply
    }
};

// Linux v6.18 leds-qcom-lpg.c lpg_pwm_get_state. Report only programmed
// values, never infer output at the pin, fan supply or RPM from them.
struct Lpg {
    enum : int { Absent=0, Ok=2, Layout=-1, Mapping=-2, Timeout=-3, Denied=-4,
                 Identity=-5, Invalid=-6, Changed=-7, Busy=-8, Profile=-9 };
    int state = Absent;
    unsigned page = 0, reg = 0;
    Pwm control{};
    unsigned kind = 0, dutyBp = 0;
    uint64_t periodNs = 0;
    int match = -1;
    // Preserve the actual timing words for independent host-side checks.
    // No extra register reads. Publish only after both passes agree.
    unsigned clockWord = 0, dividerWord = 0, valueWord = 0;
    // PM8550 GPIO9 routes the configured PWM to the board. Keep the
    // observations independent: even a valid timer cannot prove routing.
    struct Route {
        int state = Absent;
        unsigned subtype = 0;
        uint8_t ctrl[7] = {};
        bool func1() const {
            // Output mode, VIN0, no DTEST, FUNC1 source, push-pull,
            // master enabled. Report inversion and strength as raw bits.
            return state==Ok && ctrl[0]==1 && ctrl[1]==0 && !(ctrl[3]&0x80) &&
                   (ctrl[4]&0x7f)==2 && !(ctrl[5]&0xfcu) && ctrl[6]==0x80;
        }
        bool matchesBoard() const {
            // output-high requests the LV/MV output inversion bit.
            // PMIC_GPIO_STRENGTH_LOW (DT value 3) maps to register 1.
            return func1() && ctrl[4]==0x82 && ctrl[5]==1;
        }
    } route{};
    // L16B is also described as a 2.8 V radio supply. Even a valid
    // 3.312 V request and VREG_READY do not grant a voltage vote.
    struct Rail {
        int state = Absent;
        unsigned subtype = 0, status = 0, enable = 0, requestMv = 0;
        bool same(const Rail &other) const {
            return subtype==other.subtype && status==other.status &&
                   enable==other.enable && requestMv==other.requestMv;
        }
        // PMIC5 PLDO MV subtypes 500, 510, 512 and 515 only. Reject
        // LV, N-LDO, vibrator and unknown layouts before STATUS/VSET.
        static constexpr bool supported(unsigned sub) {
            return (sub>=99 && sub<=102) || (sub>=122 && sub<=125) ||
                   (sub>=144 && sub<=147) || sub==179;
        }
        int ready() const {
            // OCP, unknown high flags, HW override or disagreement
            // between software enable and readiness are inconclusive.
            if (state!=Ok || (status&0x60) || (enable&~0x80u) ||
                ((status^enable)&0x80)) return -1;
            return int(enable>>7);
        }
    } rail{};
    bool timing(unsigned clock, unsigned divider, unsigned value) {
        periodNs=0; dutyBp=0; match=-1;
        clockWord=dividerWord=valueWord=0;
        const bool high = kind == 0x130c;
        if (!high && kind != 0x130b) return false;
        const unsigned source = clock & (high ? 7u : 3u);
        if (!source || source > (high ? 4u : 3u) || (clock & ~(high ? 0x77u : 7u)) ||
            (divider & ~0x67u)) return false;
        const unsigned bits = high ? 8 + (clock >> 4) : (clock & 4) ? 9 : 6;
        const unsigned limit = (1u << bits) - 1;
        if (value > limit) return false;
        constexpr unsigned rates[] = {0,1024,32768,19200000,76800000}, divs[] = {1,3,5,6};
        const uint64_t ticks = uint64_t(limit) * divs[divider >> 5] * (1u << (divider & 7));
        periodNs = (ticks * 1000000000ull + rates[source] - 1) / rates[source];
        dutyBp = (10000u * value + limit/2) / limit;
        match = configuredGrade(kind,clock,divider,value);
        clockWord=clock;
        dividerWord=divider;
        valueWord=value;
        return true;
    }
};

#if defined(NX729J_WCN) && NX729J_WCN
// PM8550@1, pm8350c_pwm_data channel index 3, no access to PWM_SYNC,
// latches, IRQ status, LUT or test registers. Read the enable first.
template<class Read>
Lpg sampleLpg(const br_arbiter &arb, Read read) {
    using namespace nx_usb::sense_detail;
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) return {Lpg::Busy};
    if (!layout(arb)) return {Lpg::Layout};
    constexpr unsigned pages[] = {0x101, 0x1eb};
    Channel ch[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        if (!ch[i].find(arb, pages[i]) || ch[i].owner == ~0u) return {Lpg::Mapping, pages[i]};
    }
    if (ch[0].apid == ch[1].apid) return {Lpg::Mapping};
    Lpg error{}, result{};
    auto byte = [&](unsigned i, uint8_t reg, uint8_t &v) {
        error = {Lpg::Changed, pages[i], reg};
        if (!layout(arb) || !ch[0].valid(arb) || !ch[1].valid(arb)) return false;
        const int rc = read(ch[i].apid, reg, &v);
        if (rc) {
            if (rc == 1) guard.poison();
            error.state = rc == 1 ? Lpg::Timeout : Lpg::Denied;
            return false;
        }
        return layout(arb) && ch[0].valid(arb) && ch[1].valid(arb);
    };
    uint8_t fields[5]{};
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < 2; ++i) {
            uint8_t type = 0, sub = 0;
            if (!byte(i, 4, type) || !byte(i, 5, sub)) return error;
            const unsigned id = unsigned(type) << 8 | sub;
            if (i == 0 ? id != 0x5149 : (id != 0x130b && id != 0x130c))
                return {Lpg::Identity, pages[i], 4};
            if (i) {
                if (pass && result.kind != id) return {Lpg::Changed, pages[i], 5};
                result.kind = id;
            }
        }
        auto stable = [&](unsigned index, uint8_t offset) {
            uint8_t value = 0;
            if (!byte(1, offset, value) || (pass && fields[index] != value)) return false;
            fields[index] = value;
            return true;
        };
        if (!stable(0, 0x46)) return error;
        Pwm control{true, pages[1], 0x46, fields[0], fields[0]};
        if (control.enabled() < 0) return {Lpg::Invalid, pages[1], 0x46};
        if ((fields[0] & 0x86u) == 0x84u) {
            if (!stable(1, 0x41) || !stable(2, 0x42) || !stable(3, 0x44) || !stable(4, 0x45))
                return error;
            uint8_t end = 0;
            if (!byte(1, 0x46, end) || end != fields[0]) return error;
            if (!result.timing(fields[1], fields[2], fields[3] | (unsigned(fields[4]) << 8)))
                return {Lpg::Invalid, pages[1], 0x41};
        }
        if (pass) result.control.after = fields[0];
        else result.control = control;
    }
    for (unsigned i = 0; i < 2; ++i) {
        Channel end{};
        if (!layout(arb) || !end.find(arb, pages[i]) || end.apid != ch[i].apid || !ch[i].valid(arb))
            return {Lpg::Changed, pages[i]};
    }
    result.state = Lpg::Ok;
    return result;
}

// Linux v6.18 pinctrl-spmi-gpio.c LV/MV layout. This query is only
// attempted after a successful LPG query. Never access the regulator
// or the real-time input, interrupt, test or LPG sync registers.
template<class Read>
Lpg::Route sampleRoute(const br_arbiter &arb, Read read) {
    using namespace nx_usb::sense_detail;
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) return {Lpg::Busy};
    if (!layout(arb)) return {Lpg::Layout};
    constexpr unsigned pages[] = {0x101,0x190};
    Channel channels[2]{};
    for (unsigned i=0;i<2;++i) {
        if (!channels[i].find(arb,pages[i]) || channels[i].owner==~0u) return {Lpg::Mapping};
    }
    if (channels[0].apid==channels[1].apid) return {Lpg::Mapping};
    auto valid = [&] { return layout(arb) && channels[0].valid(arb) && channels[1].valid(arb); };
    auto get = [&](unsigned i, uint8_t reg, uint8_t &byte) -> int {
        if (!valid()) return Lpg::Changed;
        const int rc=read(channels[i].apid,reg,&byte);
        if (rc==1) { guard.poison(); return Lpg::Timeout; }
        if (rc) return Lpg::Denied;
        if (!valid()) return Lpg::Changed;
        return byte==0xff ? Lpg::Invalid : 0;
    };
    Lpg::Route pin{};
    for (unsigned pass=0;pass<2;++pass) {
        for (unsigned i=0;i<2;++i) {
            uint8_t type=0, sub=0;
            if (int rc=get(i,4,type)) return {rc};
            if (int rc=get(i,5,sub)) return {rc};
            if (i==0 ? type!=0x51 || sub!=0x49 : type!=0x10 || sub<0x10 || sub>0x13)
                return {Lpg::Identity};
            if (i && pass && pin.subtype!=sub) return {Lpg::Changed};
            if (i) pin.subtype=sub;
        }
        for (unsigned j=0;j<7;++j) {
            uint8_t v=0;
            if (int rc=get(1,uint8_t(0x40+j),v)) return {rc};
            if (pass && pin.ctrl[j]!=v) return {Lpg::Changed};
            pin.ctrl[j]=v;
        }
    }
    for (unsigned i=0;i<2;++i) {
        Channel end{};
        if (!valid() || !end.find(arb,pages[i]) || end.apid!=channels[i].apid || !valid())
            return {Lpg::Changed};
    }
    pin.state=Lpg::Ok;
    return pin;
}

// HyperOS4 DTBO 14: /fragment@13 periph-1d0-supply -> L16B, an alias
// of fan,avdd-supply. Humu bitmap c60ac2f1 includes PID d0. Observe only
// the requested selector. Do not read a latch or assume fan ownership.
template<class Read>
Lpg::Rail sampleRail(const br_arbiter &arb, Read read) {
    using namespace nx_usb::sense_detail;
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) return {Lpg::Busy};
    if (!layout(arb)) return {Lpg::Layout};
    constexpr unsigned pages[] = {0x101,0x1d0};
    Channel ch[2]{};
    for (unsigned i=0;i<2;++i) {
        if (!ch[i].find(arb,pages[i]) || ch[i].owner==~0u) return {Lpg::Mapping};
    }
    if (ch[0].apid==ch[1].apid) return {Lpg::Mapping};
    auto stable=[&] {return layout(arb) && ch[0].valid(arb) && ch[1].valid(arb);};
    auto get=[&](unsigned i,uint8_t off,uint8_t &v)->int {
        if (!stable()) return Lpg::Changed;
        const int rc=read(ch[i].apid,off,&v);
        if (rc==1) {guard.poison();return Lpg::Timeout;}
        if (rc) return Lpg::Denied;
        if (!stable()) return Lpg::Changed;
        return v==0xff ? Lpg::Invalid : 0;
    };
    Lpg::Rail first{};
    for (unsigned pass=0;pass<2;++pass) {
        uint8_t type=0,sub=0;
        for (unsigned i=0;i<2;++i) {
            if (int rc=get(i,4,type)) return {rc};
            if (int rc=get(i,5,sub)) return {rc};
            if (i==0 ? type!=0x51 || sub!=0x49 : type!=4 || !Lpg::Rail::supported(sub))
                return {Lpg::Identity, i && type==4 ? unsigned(sub) : 0u};
        }
        if (pass && first.subtype!=sub) return {Lpg::Changed};
        // Bracket both voltage bytes with STATUS and EN_CTL, then
        // repeat the entire observation including the peripheral IDs.
        constexpr uint8_t offsets[]={8,0x46,0x40,0x41,0x46,8};
        uint8_t v[6]{};
        for (unsigned i=0;i<6;++i) if (int rc=get(1,offsets[i],v[i])) return {rc};
        if (v[0]!=v[5] || v[1]!=v[4]) return {Lpg::Changed};
        const unsigned mv=v[2] | (unsigned(v[3])<<8);
        // Linux pm8550_vreg_data ldo16: PLDO 1504..3544 mV, 8 mV step.
        // Zero is permitted only for an idle, disabled, unconfigured rail.
        if ((!mv && ((v[0]|v[1])&0x80)) || (mv && (mv<1504 || mv>3544 || (mv&7))))
            return {Lpg::Invalid};
        Lpg::Rail now{Lpg::Ok,sub,v[0],v[1],mv};
        if (pass && !first.same(now)) return {Lpg::Changed};
        first=now;
    }
    for (unsigned i=0;i<2;++i) {
        Channel end{};
        if (!stable() || !end.find(arb,pages[i]) || end.apid!=ch[i].apid || !stable())
            return {Lpg::Changed};
    }
    return first;
}
#endif

enum class State { Invalid, Changed, Foreign, Mux, Output, Pull, Drive, Unknown, Ok };

// Linux v6.18 drivers/pinctrl/qcom/pinctrl-sm8550.c PINGROUP and
// pinctrl-msm.c msm_pinmux_set_mux. On a shared pad, bit 12 set means
// TLMM has claimed it. Neither ownership nor pin settings are changed here.
constexpr uint32_t egpioPresent = 1u << 11, egpioEnable = 1u << 12;
constexpr uint32_t shared = egpioPresent | egpioEnable, strongPull = 1u << 13;

inline State configuration(uint32_t cfg) {
    if (cfg == ~0u) return State::Invalid;
    if ((cfg & ~(0x3ffu | shared | strongPull)) || (cfg & shared) == egpioEnable)
        return State::Unknown;
    if ((cfg & shared) == egpioPresent) return State::Foreign;
    if (cfg & (15u << 2)) return State::Mux;
    if (cfg & (1u << 9)) return State::Output;
    if ((cfg & (strongPull | 3u)) != 3u) return State::Pull;
    return (cfg & ~shared) == expected ? State::Ok : State::Drive;
}

// Optional independently validated falling-edge count. A complete window
// requires no lost edges, reset, sleep, or pin ownership/configuration
// change. Linux DTS specifies two falling edges/rev, but the vendor's
// 500 ms conversion differs. Require a calibrated PPR and upper bound.
// There is deliberately no counter producer or interrupt setup here.
struct TachWindow {
    bool complete = false;
    uint32_t cfg = 0, fallingEdges = 0, elapsedUs = 0;
    unsigned calibratedPpr = 0, maxRpm = 0;

    // A partial turn while coasting can be a valid observation, but
    // it is insufficient to publish an RPM or accept powered feedback.
    bool withinLimit(uint32_t verifiedCfg) const {
        if (!complete || cfg != verifiedCfg || configuration(cfg) != State::Ok ||
            (calibratedPpr != 2 && calibratedPpr != 3) || !maxRpm || maxRpm > 0x7fffffffu ||
            fallingEdges == ~0u || elapsedUs < 500000 || elapsedUs == ~0u) return false;
        const uint64_t pulsesPerMinute = uint64_t(fallingEdges) * 60000000;
        const uint64_t divisor = uint64_t(elapsedUs) * calibratedPpr;
        // Avoid a potentially overflowing maxRpm*elapsedUs*3.
        return (pulsesPerMinute+divisor-1) / divisor <= maxRpm;
    }
    int rpm(uint32_t verifiedCfg) const {
        if (!withinLimit(verifiedCfg) || fallingEdges < calibratedPpr) return -1;
        const uint64_t pulsesPerMinute = uint64_t(fallingEdges) * 60000000;
        const uint64_t divisor = uint64_t(elapsedUs) * calibratedPpr;
        const uint64_t value = (pulsesPerMinute + divisor / 2) / divisor;
        return value ? int(value) : -1;
    }
};

struct Snapshot {
    State state = State::Invalid;
    unsigned cfg = 0, end = 0;
    int level = -1, pwmEnabled = -1;

    static const char *signal(int value) {
        return value == 0 ? "0" : value == 1 ? "1" : "na";
    }

    int report(char *text, unsigned size, TachWindow tach = {}, Lpg lpg = {}) const {
        if (!text || !size) return -EINVAL;
        text[0] = 0;
        const char *status;
        switch (state) {
        case State::Ok: status = "ok"; break;
        case State::Changed: status = "changed"; break;
        case State::Foreign: status = "egpio"; break;
        case State::Mux: status = "mux"; break;
        case State::Output: status = "output"; break;
        case State::Pull: status = "pull"; break;
        case State::Drive: status = "drive"; break;
        case State::Unknown: status = "unknown"; break;
        default: return -EIO;
        }
        const bool ready = state == State::Ok && cfg == end && configuration(cfg) == State::Ok &&
                           (level == 0 || level == 1);
        const int speed = ready ? tach.rpm(cfg) : -1;
        char rpm[12] = "na";
        if (speed >= 0) snprintf(rpm, sizeof rpm, "%d", speed);
        // Keep both raw words. Masking to ten bits silently hid EGPIO ownership.
        const int enabled = lpg.state == Lpg::Absent ? pwmEnabled :
                            lpg.state == Lpg::Ok ? lpg.control.enabled() : -1;
        const int n = snprintf(text, size, "FAN st=%s cfg=%08x end=%08x level=%s pwm_en=%s rpm=%s",
                               status, cfg, end, ready ? signal(level) : "na", signal(enabled), rpm);
        if (n > 0 && unsigned(n) < size) {
            if (lpg.state == Lpg::Absent) return n;
            char grade[3] = "na";
            if (lpg.match>=0 && lpg.match<=5) {grade[0]=char('0'+lpg.match);grade[1]=0;}
            const int m = enabled == 1 && lpg.periodNs ?
                snprintf(text+n, size-n, " lpg=2 kind=%04x duty_bp=%u period_ns=%llu timer_match=%s "
                         "enable=%02x timing=%02x/%02x/%04x", lpg.kind, lpg.dutyBp,
                         (unsigned long long)lpg.periodNs,grade,lpg.control.before,
                         lpg.clockWord,lpg.dividerWord,lpg.valueWord) :
                lpg.state == Lpg::Ok ?
                snprintf(text+n, size-n, " lpg=2 kind=%04x duty_bp=na period_ns=na enable=%02x",
                         lpg.kind,lpg.control.before) :
                snprintf(text+n, size-n, " lpg=%d page=%03x reg=%02x duty_bp=na period_ns=na",
                         lpg.state, lpg.page, lpg.reg);
            if (m > 0 && unsigned(m) < size - n) {
                const auto &pin=lpg.route;
                if (pin.state==Lpg::Absent) return n+m;
                const unsigned used=unsigned(n+m);
                const auto *v=pin.ctrl;
                const int extra=pin.state==Lpg::Ok ?
                    snprintf(text+used,size-used," pmgpio9=2 subtype=%02x ctrl=%02x/%02x/%02x/%02x/%02x/%02x/%02x func1=%u route_match=%u",
                             pin.subtype,unsigned(v[0]),unsigned(v[1]),unsigned(v[2]),unsigned(v[3]),
                             unsigned(v[4]),unsigned(v[5]),unsigned(v[6]),unsigned(pin.func1()),unsigned(pin.matchesBoard())) :
                    snprintf(text+used,size-used," pmgpio9=%d func1=na",pin.state);
                if (extra>0 && unsigned(extra)<size-used) {
                    const unsigned pos=used+unsigned(extra);
                    const auto &rail=lpg.rail;
                    if (rail.state==Lpg::Absent) return int(pos);
                    const int length=rail.state==Lpg::Ok ?
                        snprintf(text+pos,size-pos," l16b=2 ldo_sub=%02x status=%02x en_ctl=%02x "
                                 "request_mv=%u ready=%s shared=1 applied=0",rail.subtype,rail.status,
                                 rail.enable,rail.requestMv,signal(rail.ready())) :
                        snprintf(text+pos,size-pos," l16b=%d ldo_sub=%02x ready=na shared=1 applied=0",
                                 rail.state,rail.subtype);
                    if (length>0 && unsigned(length)<size-pos) return int(pos)+length;
                }
            }
        }
        text[0] = 0;
        return -EOVERFLOW;
    }
};

inline Snapshot decode(uint32_t before, uint32_t io, uint32_t after, Pwm pwm = {}) {
    // IO bit 1 is the output latch. Reject unexpected upper bits.
    if (before == ~0u || after == ~0u || (io & ~3u)) return {};
    const State state = before == after ? configuration(before) : State::Changed;
    return {state, before, after, state == State::Ok ? int(io & 1u) : -1, pwm.enabled()};
}

// Window has the same read-only interface as nx_tsens::Region. No access
// to INTR_CFG (+8), INTR_STATUS (+12), neighboring pins or PMIC windows.
template<class Window>
inline Snapshot readPin(Window &pin, Pwm pwm = {}) {
    if (!pin.open(tachAddress)) return {};
    const uint32_t before = pin.read(0);
    if (before == ~0u) return {};
    const uint32_t io = configuration(before) == State::Ok ? pin.read(4) : 0;
    const uint32_t after = pin.read(0);
    return decode(before, io, after, pwm);
}

template<class Window>
inline Snapshot sample(Pwm pwm = {}) {
    Window pin;
    return readPin(pin,pwm);
}

// A full pre-claim LPG/route/rail observation spans several SPMI
// transactions. Recheck ownership across that interval using CONFIG only.
// Never combine a former owner's input level with the new configuration.
template<class Window, class Ready, class Observe>
int observe(char *text,unsigned size,Ready ready,Observe observer) {
    if (!text || size<2) return -EINVAL;
    text[0]=0;
    if (!ready()) return -EBUSY;
    Window pin;
    const auto first=readPin(pin);
    if (!ready()) return -EBUSY;
    if (first.state==State::Invalid) return -EIO;
    if (first.state==State::Changed) return first.report(text,size);
    Lpg lpg{};
    if (const int rc=observer(&lpg,ready)) return rc;
    if (!ready()) return -EBUSY;
    const uint32_t end=pin.read(0);
    if (!ready()) return -EBUSY;
    if (end!=first.cfg) return decode(first.cfg,0,end).report(text,size);
    return first.report(text,size,{},lpg);
}
} // namespace nx_fan
