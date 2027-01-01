// SPDX-License-Identifier: BSD-2-Clause-Patent
// One live Type-C observation. No port commands, USB controller accesses,
// GPIO direction changes, regulator votes, or reuse of cached PMIC data.
#pragma once
#include "NxUsbObserver.h"
#include "NxUsbSense.h"
#include "NxEusb2.h"
#include "NxQmp.h"

namespace nx_port_live {
// PM8550B on the NX729J. Only a fact about the repeater's current
// configuration, never a claim on the PHY or proof of a data role.
struct Repeater {
    const char *state = "unknown";
    uint32_t kind = 0;
    uint8_t ok = 0, enable = 0, force = 0, value = 0;
    nx_eusb2::Tune tune{};
    bool tuned = false;
};

// state=2 only means that the PMIC sample was stable. Unknown readings are
// deliberately distinct from no cable, no VBUS, and an idle display engine.
struct Status {
    int state = -9; // -9 unavailable, -8 observer unavailable, -7..-1 see sensePort
    nx_usb::Sense raw{};
    enum Attach { Unknown, Detached, Attached } attach = Unknown;
    const char *cc = "unknown";
    const char *power = "unknown";
    const char *vbus = "unknown";
    const char *data = "unknown";
    const char *dp = "unknown";
    const char *peer = "unknown";
    uint8_t src = 0;
    Repeater repeater{};
    bool ucsiValid = false;
    uint32_t ucsi = 0;
    uint32_t generation = 0;
    int pin11=-1;
    bool directionMatches() const {
        return state==2 && attach==Attached && pin11==int((raw.misc>>1)&1u);
    }
    nx_qmp::Contact contact() const {
        if (!ucsiValid || !generation || !directionMatches() ||
            raw.model!=nx_usb::sense_detail::model || raw.kind!=nx_usb::sense_detail::typeC ||
            raw.misc>255 || raw.sink>255 || raw.sm>255) return {};
        return {generation,ucsi,uint8_t(raw.misc),uint8_t(raw.sink),src,uint8_t(raw.sm),true};
    }
    nx_usb::SenseMismatch mismatch{};
    int failedApid = -1;
    uint32_t failedPpid = 0, failedStatus = 0;
    uint8_t failedReg = 0;
    // A mismatched SM pair can still carry negative CC evidence.
    // This is printed only, never a role, detach or power decision.
    bool openHint = false;
    bool resampled5V = false; // fresh pair only, never the mismatched word
};

// Linux v6.18 drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c:47-59,
// 376-441. Report the PMIC CC indication, not the state of the USB/DP mux.
// The full NX729J Linux tree uses GPIO11 for mux orientation. We do not
// configure that pin or assume its firmware pinmux here.
inline Status decode(const nx_usb::Sense &s, uint8_t src = 0) {
    Status r{};
    r.raw = s;
    r.state = s.state;
    if (s.state != 2) return r;
    if (s.model != nx_usb::sense_detail::model || s.kind != nx_usb::sense_detail::typeC ||
        s.misc > 255 || s.sm > 255 || s.sink > 255) {
        r.state = -9;
        return r;
    }
    if (nx_usb::portSignal(s) == nx_usb::PortSignal::Safe0V) {
        r.attach = Status::Detached;
        r.cc = r.power = r.data = r.peer = "none";
        r.vbus = "absent";
        return r;
    }
    constexpr uint32_t attached = 1, cc2 = 2, debounce = 8, error = 16, detected = 32, source = 64;
    if ((s.misc & (attached | debounce)) != (attached | debounce)) return r;
    if (s.misc & error) {
        r.vbus = "error";
        return r;
    }
    // VCONN_OC alone does not establish a VBUS fault. Withhold both
    // roles and leave the repeater untouched even if UCSI looks valid.
    if (s.misc & nx_usb::sense_detail::vconnOc) return r;
    if ((s.misc & detected) && (!s.sm || (s.sm & 0xc0))) return r;
    if (!(s.misc & source) && nx_usb::portSignal(s) != nx_usb::PortSignal::Sink5V) return r;
    if (s.misc & source) {
        // Linux v6.18 qcom_pmic_typec_port.c:35-42,390-415. SRC_HIGH_BATT
        // is independent. Do not turn an accessory or ambiguous bits into Rd.
        r.src = src;
        switch (src & ~0x20u) {
        case 8: r.peer = "rd-open"; break;
        case 4: r.peer = "rd-ra"; break;
        case 2: r.peer = "ra-open"; break;
        case 1: r.peer = "audio"; break;
        case 16: r.peer = "debug"; break;
        }
        // SNK_SRC_MODE is the PMIC mode, not evidence that a USB
        // peripheral is present. Ra alone can be just the cable. Debug
        // and audio have separate terminations. Keep their raw evidence,
        // but do not infer a USB source or inspect the repeater for them.
        const unsigned rd = src & ~0x20u;
        if ((rd != 4 && rd != 8) || (s.sink & 0x7fu)) return r;
    } else {
        r.peer = s.sink == 8 ? "rp-default" : s.sink == 4 ? "rp-1p5" : "rp-3";
    }
    r.attach = Status::Attached;
    r.cc = (s.misc & cc2) ? "cc2" : "cc1";
    r.power = (s.misc & source) ? "source" : "sink";
    // VBUS_DETECT is not a voltage measurement or authorization to source.
    if (s.misc & detected) r.vbus = "present";
    else if ((s.sm & 0xe0) == 0xc0) r.vbus = "absent";
    return r;
}

// KFCheems sm8550-nubia-nx729j.dts:936,1163 -> pm8550b.dtsi phy@fd00.
// BOOT.MXF.2.5.1@c60ac2f1 hw_module_type.h:46,549 (INTERFACE:EUSB_REPEATER).
// Linux v6.18 phy-qcom-eusb2-repeater.c checks RPTR_OK and distinguishes
// host's forced 19.2 MHz from device mode, which clears both force bits.
// The setting can survive disconnect. Never infer a negotiated role from it.
template<class Read>
inline void inspectRepeater(Status &s, const br_arbiter &arb, const nx_usb::SenseChannels &cc, Read read) {
    using namespace nx_usb::sense_detail;
    constexpr unsigned page = 0x7fd;
    Channel rep{};
    auto &out = s.repeater;
    if (!layout(arb) || !rep.find(arb, page)) { out.state = "unmapped"; return; }
    if ((rep.owner & 7u) != arb.ee) { out.state = "foreign"; return; }
    auto byte = [&](const Channel &ch, uint8_t reg, uint8_t &value) {
        if (!layout(arb) || !cc.port.valid(arb) || !cc.revision.valid(arb) || !rep.valid(arb)) return false;
        const int rc = read(ch.apid, reg, &value);
        if (rc) {
            out.state = rc == 1 ? "timeout" : "error";
            s.failedPpid = (ch.map >> 8) & 0xfff;
        }
        return !rc;
    };
    out.state = "changed";
    Repeater last{};
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint8_t type = 0, sub = 0, misc = 0;
        if (!byte(rep, 4, type) || !byte(rep, 5, sub)) return;
        out.kind = (uint32_t(type) << 8) | sub;
        if (out.kind != 0x0b0e) { out.state = "type"; return; }
        Repeater t{};
        if (!byte(rep, 8, t.ok) || !byte(rep, 0x46, t.enable) ||
            !byte(rep, 0xe8, t.force) || !byte(rep, 0xed, t.value)) return;
        if (t.ok!=255 && (t.ok & 0x80) && t.enable==0x80 && t.force!=255 && t.value!=255) {
            if (!nx_eusb2::tuning([&](uint8_t reg, uint8_t &v) {return byte(rep,reg,v);},t.tune)) return;
            t.tuned = t.tune.current!=255 && t.tune.squelch!=255 && t.tune.preemphasis!=255;
        }
        if (!byte(cc.port, 0x0b, misc) || !layout(arb) || !cc.port.valid(arb) ||
            !cc.revision.valid(arb) || !rep.valid(arb)) return;
        if (misc != s.raw.misc) {
            const auto before = s.raw.misc;
            s = Status{};
            s.state = -7;
            s.mismatch = {pass ? "misc-rep2" : "misc-rep1", before, misc};
            return;
        }
        if (pass && (last.ok != t.ok || last.enable != t.enable ||
                     last.force != t.force || last.value != t.value || !(last.tune==t.tune))) return;
        last = t;
    }
    Channel end{};
    if (!end.find(arb, page) || end.apid != rep.apid || !rep.valid(arb)) return;
    out.ok = last.ok; out.enable = last.enable; out.force = last.force; out.value = last.value;
    out.tune = last.tune; out.tuned = last.tuned;
    if (out.ok == 255 || out.enable == 255 || out.force == 255 || out.value == 255) out.state = "invalid";
    else if (!(out.enable & 0x80)) out.state = "off";
    else if (!(out.ok & 0x80)) out.state = "not-ready";
    else if ((out.force ^ out.value) & 0x40) out.state = "mixed";
    else out.state = out.force & 0x40 ? "forced" : "unforced";
}

// Caller owns the mappings. One bounded attempt using the same observer
// lease as the startup USB and charger samplers. A timeout retires the
// observer rather than risking collision with an outstanding command.
template<class Read>
inline Status sample(const br_arbiter &arb, Read read, nx_usb::SenseChannels *edge = nullptr) {
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) {
        Status r{};
        r.state = -8;
        return r;
    }
    unsigned sinkReads = 0;
    bool noRp = true;
    auto observe = [&](int apid, uint8_t reg, uint8_t *value) {
        const int rc = read(apid, reg, value);
        if (rc == 1) guard.poison();
        // The only 0x06 in sensePort is the already requested SNK_STATUS.
        if (!rc && reg == 0x06) { ++sinkReads; noRp &= *value == 0; }
        return rc;
    };
    nx_usb::SenseChannels channels{};
    uint8_t src = 0;
    nx_usb::SenseMismatch why{};
    uint32_t failedPpid = 0;
    const auto raw = nx_usb::sensePort(arb, observe, &channels, &src, &why, &failedPpid, edge);
    auto result = decode(raw, src);
    result.failedPpid = failedPpid;
    if (raw.state == -7) {
        result.mismatch = why;
        // NX729J open port observations 0xc2 <-> 0xc3 with MISC=0x82.
        // Stop at the original mismatch, before the second closing MISC.
        // No extra access or normalisation of raw status. A floating hub
        // with no visible Rd can produce this same pattern.
        result.openHint = why.smPair && sinkReads == 2 && noRp &&
            why.miscEnd1 == 0x82 && why.miscStart2 == 0x82 &&
            (why.before ^ why.after) == 1 && (why.before & ~1u) == 0xc2;
    }
    if (result.attach == Status::Attached) inspectRepeater(result, arb, channels, observe);
    return result;
}

// One EE0 observation. Use the validated channel's saved PPID and the
// exact status from br_wait_status. Neither needs a second access.
namespace detail {
template<class Ready>
inline Status mappedOnce(const br_arbiter &arb, volatile uint32_t *observer, Ready &ready, bool &dropped,
                         nx_usb::SenseChannels *edge = nullptr) {
    dropped = false;
    if (!ready()) return {};
    int failedApid = -1;
    uint8_t failedReg = 0;
    uint32_t failure = 0;
    bool stopped = false, completedDrop = false;
    auto s = sample(arb, [&](int apid, uint8_t reg, uint8_t *out) {
        // A lost readiness check is not a timed-out hardware transaction.
        // Stop issuing commands, including during the optional repeater read.
        if (!ready()) { stopped = true; return 2; }
        const int rc = br_read8_status(observer, &arb, apid, reg, out, &failure);
        if (rc) {
            failedApid = apid;
            failedReg = reg;
            // Linux a79543c drivers/spmi/spmi-pmic-arb.c, v7 uses
            // check_chnl_status_v1. Require exactly DONE | DROPPED.
            completedDrop = rc == 2 && failure == 0x09;
        }
        return rc;
    }, edge);
    if (stopped || !ready()) return {};
    s.failedApid = failedApid;
    s.failedReg = failedReg;
    s.failedStatus = failure;
    dropped = completedDrop;
    return s;
}
inline bool retryDrop(const Status &first, bool dropped) {
    return dropped && ((first.failedPpid == 0x72b && first.failedReg == 0x0b) ||
                       (first.failedPpid == 0x7fd &&
                        (first.failedReg == 0x04 || first.failedReg == 0x46)));
}
} // namespace detail

// Plain powered hosts and OTG always get a single attempt.
template<class Ready>
inline Status sampleMapped(const br_arbiter &arb, volatile uint32_t *observer, Ready ready) {
    bool dropped;
    return detail::mappedOnce(arb, observer, ready, dropped);
}

// Desktop diagnostics only. The fbbecf0 powered display also dropped
// RPTR_PERPH_TYPE (7fd:04), before the existing enable read (7fd:46).
// Discard the entire observation, including any completed CC
// pair. Reacquire the observer and rediscover the APIDs before starting
// at REVID again. The caller brackets both attempts with the same GPIO,
// UCSI and PAN freshness checks. Never retry a byte inside a sample.
template<class Ready>
inline Status sampleInteractive(const br_arbiter &arb, volatile uint32_t *observer, Ready ready) {
    bool dropped;
    const auto first = detail::mappedOnce(arb, observer, ready, dropped);
    if (!detail::retryDrop(first,dropped)) return first;
    return detail::mappedOnce(arb, observer, ready, dropped);
}

// Exact powered monitor only. The caller brackets both observations
// with GPIO11 and fresh UCSI/PAN, and the host also requires a live
// paired USBIN measurement. An edge is NEVER a valid sample. Reopen
// the observer at REVID once, without sharing any CC or repeater data.
// The desktop-only DONE|DROPPED rule cannot chain a third attempt.
template<class Ready,class Pin,class Clock>
inline Status sampleDisplayMapped(const br_arbiter &arb, volatile uint32_t *observer,
                                  Ready ready, Pin pin, Clock clock, bool desktop=false) {
    const uint64_t start=clock();
    uint64_t last=start;
    const auto inTime=[&]() {
        const uint64_t now=clock();
        if (now<last || now-start>=100) return false;
        last=now;
        return ready();
    };
    bool dropped;
    nx_usb::SenseChannels edge{};
    const auto first=detail::mappedOnce(arb,observer,inTime,dropped,&edge);
    if (desktop && detail::retryDrop(first,dropped))
        return detail::mappedOnce(arb,observer,inTime,dropped);
    if (!edge.initialized || first.state!=-7 || !first.mismatch.smPair || dropped ||
        first.failedApid>=0 || first.failedPpid || first.failedStatus) return first;
    const auto misc=first.mismatch.miscEnd1;
    const auto samePort=[&]() {
        return inTime() && pin()==int((misc>>1)&1) && nx_usb::sense_detail::layout(arb) &&
               edge.revision.valid(arb) && edge.port.valid(arb);
    };
    if (!samePort()) return first;
    auto current=detail::mappedOnce(arb,observer,inTime,dropped);
    if (current.state!=2 || current.failedApid>=0 || current.failedPpid || current.failedStatus)
        return current;
    if (current.attach!=Status::Attached || current.raw.misc!=misc || current.raw.sink!=2 ||
        current.src || !nx_usb::sense_detail::displaySm(current.raw.sm) || !samePort())
        return first;
    current.resampled5V=true;
    return current;
}

// Optional snapshots from qcom_ucsi_connection and sheng_dp_is_active.
// QcomDwc3@7c13943 QcomUcsi.h ucsi_apply_conn_status, connector 1.
// A PD power role alone cannot determine a data role. Even a UCSI host
// role does not establish that the xHCI stack has enumerated a device.
inline void link(Status &r, bool valid, uint32_t ucsi, bool dpActive) {
    r.generation = 0;
    r.ucsiValid = valid;
    r.ucsi = valid ? ucsi : 0;
    r.dp = dpActive ? "active" : "inactive"; // local driver only, not sink presence
    r.data = r.attach == Status::Detached ? "none" : "unknown";
    if (!valid || r.state != 2 || r.attach != Status::Attached || !(r.raw.misc & 32u) ||
        !nx_ucsi::View::sameAttachment(ucsi) || !(ucsi & (1u << 21)) ||
        bool(ucsi & (1u << 20)) != bool(r.raw.misc & 64u)) return;
    const bool source = r.raw.misc & 64u;
    const unsigned rd = r.src & ~0x20u;
    if (source && rd != 4 && rd != 8) return;
    // UCSI 1.x GET_CONNECTOR_STATUS (Linux ucsi.h:333-355). Only PD
    // allows a power sink acting as a data host, or the opposite swap.
    const unsigned mode = (ucsi >> 16) & 7u;
    if (!mode || mode > 5) return;
    // Reject stale/conflicting explicit Type-C current indications.
    // UCSI 1.x modes 4/5 describe Rp 1.5 A/3 A. A PD contract supersedes
    // Rp, and a source reports Rd instead. Neither is checked as a sink.
    if (!source && ((mode == 4 && r.raw.sink != 4) || (mode == 5 && r.raw.sink != 2))) return;
    const unsigned partner = ucsi >> 29;
    if (partner == 1 && (!source || mode == 3)) r.data = "device"; // DFP partner
    if ((partner == 2 || partner == 4) && (source || mode == 3)) r.data = "host"; // UFP or cable + UFP
}

// GPIO11 has no attachment flag. Bracket one PMIC observation with live
// reads, keeping incomplete or conflicting directions out of USB routing.
template<class Read, class Sample>
inline Status withDirection(Read read, Sample take) {
    const int first=nx_dp_switch::orientation(read);
    Status r=take();
    r.pin11=first>=0 && r.state==2 && nx_dp_switch::orientation(read)==first ? first : -1;
    return r;
}

// Bracket the SPMI observation with two snapshots. Never combine an old
// connector status with a new insertion, even at identical power and CC.
template<class Connection, class Sample>
inline Status connectedSample(Connection connection, Sample take, bool dpActive) {
    uint32_t gen = 0, state = 0, gen2 = 0, state2 = 0;
    const bool before = connection(&gen, &state);
    Status r = take();
    const bool valid = before && gen && connection(&gen2, &state2) && gen == gen2 && state == state2;
    link(r, valid, state, dpActive);
    if (valid) r.generation=gen;
    if (r.attach==Status::Attached && !r.directionMatches()) r.data="unknown";
    return r;
}

// Read-only CC evidence, intentionally derived at formatting time. Keep it
// out of portSignal(), the repeater access gate and UCSI data role checks.
// Linux v6.18 drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c:24-59,
// 376-441 masks status to bits 6:0 (sink) or 4:0 (source). Never guess a
// default termination for a mixed or unsupported bit pattern.
struct CcReport {
    const char *mode = "unknown";
    const char *termination = "unknown";
};

inline CcReport ccReport(const Status &s) {
    if (s.state != 2 || (s.raw.misc & nx_usb::sense_detail::vconnOc)) return {};
    const auto &r = s.raw;
    constexpr unsigned attached = 1, orientation = 2, debounce = 8, error = 16,
                       detected = 32, source = 64, water = 128;
    if (!(r.misc & attached)) {
        // CC_ORIENTATION and WATER_DETECTION_STATUS are independent of
        // CC_ATTACHED. Report only an open CC indication, never a validated
        // detach, unless the existing strict safety path already did so.
        if (!(r.misc & ~(orientation | water)) && !(r.sink & 0x7f) && (r.sm & 0xe0) == 0xc0)
            return {"open", "none"};
        return {};
    }
    if (!(r.misc & debounce) || (r.misc & error) ||
        ((r.misc & detected) && (!r.sm || (r.sm & 0xc0)))) return {};
    if (r.misc & source) {
        switch (s.src & 0x1fu) {
        case 8: return {"source", "rd-open"};
        case 4: return {"source", "rd-ra"};
        case 2: return {"source", "ra-open"};
        case 1: return {"source", "audio"};
        case 16: return {"source", "debug"};
        default: return {"source", "unknown"};
        }
    }
    switch (r.sink & 0x7fu) {
    case 8: return {"sink", "rp-default"};
    case 4: return {"sink", "rp-1p5"};
    case 2: return {"sink", "rp-3"};
    case 1: return {"sink", "rp-short"};
    case 16: return {"sink", "dam-3"};
    case 32: return {"sink", "dam-1p5"};
    case 64: return {"sink", "dam-500ma"};
    default: return {"sink", "unknown"};
    }
}

// Print has snprintf semantics. Do not publish truncated or stale results.
template<class Print>
inline int format(char *buf, unsigned capacity, const Status &s, Print print) {
    if (!buf || !capacity) return -1;
    const char *attach = s.attach == Status::Attached ? "yes" :
                         s.attach == Status::Detached ? "no" : "unknown";
    const auto evidence = ccReport(s);
    int n = print(buf, capacity,
        "typec st=%d attached=%s cc=%s power=%s vbus=%s data=%s dp=%s ucsi=%u/%08x "
        "model=%04x kind=%04x sink=%02x sm=%02x misc=%02x peer=%s src=%02x "
        "eusb=%s rep=%04x/%02x/%02x/%02x/%02x ccmode=%s term=%s",
        s.state, attach, s.cc, s.power, s.vbus, s.data, s.dp, unsigned(s.ucsiValid),
        s.ucsi, s.raw.model, s.raw.kind, s.raw.sink, s.raw.sm, s.raw.misc, s.peer, unsigned(s.src),
        s.repeater.state, s.repeater.kind, unsigned(s.repeater.ok), unsigned(s.repeater.enable),
        unsigned(s.repeater.force), unsigned(s.repeater.value), evidence.mode, evidence.termination);
    if (n < 0 || unsigned(n) >= capacity) {
        buf[0] = 0;
        return -1;
    }
    // Linux qcom_pmic_typec_port.c defines USBIN_LT_LV, VSAFE0V,
    // VSAFE5V in SM[7:5]. MISC[7] was set for both open CC and a PC
    // on this board. Expose its raw value, never a moisture diagnosis.
    if (s.state == 2) {
        const unsigned room = capacity - unsigned(n);
        const char *pin=s.pin11==0 ? "0" : s.pin11==1 ? "1" : "na";
        const char *match=s.pin11<0 || s.attach!=Status::Attached ? "na" :
                          s.directionMatches() ? "1" : "0";
        const int extra = print(buf + n, room, " sm_e0=%02x misc_bit7_raw=%u%s in11=%s cc_match=%s ucsi_gen=%u",
                                s.raw.sm & 0xe0u, (s.raw.misc >> 7) & 1u,
                                (s.raw.misc & nx_usb::sense_detail::vconnOc) ? " vconn_oc=1" : "",pin,match,
                                s.ucsiValid ? s.generation : 0u);
        if (extra < 0 || unsigned(extra) >= room) {
            buf[0] = 0;
            return -1;
        }
        n += extra;
    }
    if (s.state == 2 && s.resampled5V) {
        const unsigned room = capacity - unsigned(n);
        const int extra = print(buf+n, room, " v5_resample=1");
        if (extra < 0 || unsigned(extra) >= room) {buf[0]=0; return -1;}
        n += extra;
    }
    if (s.state == 2 && s.repeater.tuned) {
        const auto &t=s.repeater.tune;
        const unsigned room = capacity - unsigned(n);
        const int extra = print(buf+n, room, " tune=%02x/%02x/%02x profile=%s",
                                unsigned(t.current), unsigned(t.squelch), unsigned(t.preemphasis), t.name());
        if (extra < 0 || unsigned(extra) >= room) {buf[0]=0; return -1;}
        n += extra;
    }
    if (s.state == -7 || s.failedApid >= 0) {
        const auto &m = s.mismatch;
        const unsigned room = capacity - unsigned(n);
        int extra;
        if (s.state != -7)
            extra = print(buf + n, room, " spmi=%08x apid=%d ppid=%03x reg=%02x",
                          s.failedStatus, s.failedApid, s.failedPpid, unsigned(s.failedReg));
        else if (m.smPair) {
            // Preserve the strict full-byte mismatch. Even an unchanged
            // high mask is not a validated voltage or attachment sample.
            const unsigned changed = (m.before ^ m.after) & 0xe0u;
            extra = print(buf + n, room,
                          " mismatch=sm untrusted=%02x/%02x sm_e0_xor=%02x sm_low_only=%u untrusted_misc=%02x/%02x%s",
                          m.before, m.after, changed, unsigned(!changed && m.before != m.after),
                          unsigned(m.miscEnd1), unsigned(m.miscStart2), s.openHint ? " cc_open_hint=1" : "");
        } else if (m.field)
            extra = print(buf + n, room, " mismatch=%s untrusted=%02x/%02x", m.field, m.before, m.after);
        else
            extra = print(buf + n, room, " mismatch=unknown untrusted=na");
        if (extra < 0 || unsigned(extra) >= room) {
            buf[0] = 0;
            return -1;
        }
        return n + extra;
    }
    return n;
}
} // namespace nx_port_live
