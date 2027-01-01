// SPDX-License-Identifier: BSD-2-Clause-Patent
// Passive SM8550 PMIC GLINK observer. Linux drivers/soc/qcom/pmic_glink_altmode.c
// (usbc_notify, pmic_glink_altmode_sc8280xp_notify). No PAN_EN, ACK, mux or PHY I/O.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace nx_alt {
struct Sample {
    // This bounds the age of a diagnostic event. A quiet port may still be attached.
    static constexpr uint64_t freshnessMs = 30000;
    uint64_t received = 0;
    unsigned events = 0;
    uint16_t svid = 0;
    uint8_t orientation = 2, mux = 0, pin = 0, hpd = 0, irq = 0;
    bool listening = false;
    enum Problem : uint8_t { None, Mux, Svid, Orientation, Assignment, Irq, Change, Frame } problem = None;
    // Keep the most recent interrupt separate from the HPD/assignment
    // transition which still needs a later GET_CONNECTOR_STATUS. Zero is
    // a valid timestamp, including the first millisecond of a test.
    bool irqChain = false;
    uint64_t irqSince = 0;

    // Do not synthesize another PAN event or extend its lifetime. Only a
    // new, complete notification can restore an old insertion's polarity.
    void withdraw(Problem why) {
        if (!events) return;
        problem = why;
        irqChain = false;
        irqSince = 0;
        svid = mux = pin = hpd = irq = 0;
        orientation = 2;
    }

    static uint32_t word(const uint8_t *p) {
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    // True consumes a port-0 notification, including one that invalidates
    // earlier evidence. The GLINK owner also discards its USB input sample.
    bool observe(const uint8_t *p, size_t length, uint64_t now) {
        // Accept the one physical connector only. SVID is the high half of
        // hdr.opcode, never infer DisplayPort from the body or a cable alone.
        if (!listening || !p || length != 32 || word(p) != 32780 || word(p + 4) != 2 ||
            p[8] != 0x16 || p[12] != 0) return false;
        const uint16_t sid = uint16_t(word(p + 8) >> 16);
        const bool dp = p[14] == 2 || p[14] == 3;
        const unsigned assignment = p[20] & 63u;
        // Linux v6.18 phy-qcom-qmp-combo.c: SM8550 mux states C/E
        // select DP only, D/F share with USB. DPAM_HPD_OUT (0) is not
        // a pin assignment. Legacy A/B are unsupported by that PHY.
        // NO_CONN wins over residual orientation, assignments and HPD.
        problem = None;
        if (p[14] > 4) problem = Mux;
        else if (p[14] && dp != (sid == 0xff01)) problem = Svid;
        else if (p[14] && p[13] > 1) problem = Orientation;
        else if ((p[14] == 2 && assignment != 3 && assignment != 5) ||
                 (p[14] == 3 && assignment != 4 && assignment != 6)) problem = Assignment;
        // Linux drivers/usb/typec/altmodes/displayport.c requires HPD
        // high for an IRQ, including the first status update.
        else if (dp && (p[20] & 0xc0u) == 0x80u) problem = Irq;
        // serviceGlink publishes on a sequence change. Never saturate
        // or wrap to zero (reserved for no-events) and hide a detach.
        events = events == UINT32_MAX ? 1u : events + 1u;
        received = now;
        irqChain = false;
        irqSince = 0;
        if (problem != None) {
            withdraw(problem);
            return true;
        }
        svid = sid;
        mux = p[14];
        orientation = mux && p[13] <= 1 ? p[13] : 2;
        // MUX_NO_CONN with DP SVID also means disconnect. Do not retain HPD.
        pin = dp ? uint8_t(assignment) : 0;
        hpd = dp ? (p[20] >> 6) & 1u : 0;
        irq = dp ? p[20] >> 7 : 0;
        return true;
    }
    bool recent(uint64_t now) const {
        return listening && events && now >= received && now - received < freshnessMs;
    }
    bool fresh(uint64_t now) const { return problem == None && recent(now); }
    // A real HPD transition on the same C/D allocation. This distinction
    // only helps retire UCSI traffic. It does not carry an old GET or the
    // prior HPD across the transition. New observations must start over.
    bool hpdEdge(const Sample &last) const {
        return listening && last.listening && last.events && events!=UINT32_MAX &&
               last.events<events && events==last.events+1 && received>last.received &&
               problem==None && last.problem==None && last.svid==0xff01 && svid==last.svid &&
               orientation<=1 && orientation==last.orientation && pin==last.pin && mux==last.mux &&
               ((mux==2 && pin==3) || (mux==3 && pin==4)) &&
               hpd<=1 && last.hpd<=1 && hpd!=last.hpd && !irq && !last.irq &&
               !irqChain && !last.irqChain && !irqSince && !last.irqSince;
    }
    // The GLINK owner calls this once, after accepting the new PAN and
    // verifying that its predecessor was already acknowledged. HPD IRQ
    // pulses (including a return to IRQ=0) are DP service requests. Keep
    // the original GET ordering only across a continuous high HPD, never
    // a detach, a new lane assignment or an ordinary repeat. Only an active
    // stream can retain an old anchor. It never becomes fresh evidence.
    // Each interrupt keeps its own event serial, timestamp and ACK debt.
    bool carryDpIrq(const Sample &previous,unsigned liveDisplay=0) {
        const bool held=liveDisplay && liveDisplay==previous.events && previous.listening &&
            previous.problem==None && previous.received && (pin==3 || pin==4);
        if (irqChain || !fresh(received) || (!held && !previous.fresh(received)) ||
            previous.events==UINT32_MAX || events!=previous.events+1 ||
            received<=previous.received || hpd!=1 || previous.hpd!=1 ||
            (irq|previous.irq)!=1 || orientation>1 || orientation!=previous.orientation ||
            svid!=0xff01 || svid!=previous.svid || mux!=previous.mux || pin!=previous.pin ||
            !((mux==2 && (pin==3 || pin==5)) || (mux==3 && (pin==4 || pin==6)))) return false;
        const uint64_t anchor=previous.irqChain ? previous.irqSince : previous.received;
        // A still-running, independently proved SST stream can outlast the
        // initial 30 s acquisition. Do not make its old anchor fresh again.
        if (anchor>previous.received || (!held && received-anchor>=freshnessMs)) return false;
        irqSince=anchor;
        irqChain=true;
        return true;
    }
    // Callers also require a fresh, confirmed UCSI result and all PAN
    // acknowledgements. Never advance or renew a connector sample here.
    bool confirmedBy(uint64_t sampled,uint64_t now) const {
        if (!fresh(now) || sampled>now) return false;
        if (sampled>received) return true;
        return irqChain && irqSince<sampled && sampled<received && now-irqSince<freshnessMs;
    }
    const char *state(uint64_t now) const {
        if (!listening) return "offline";
        if (!events) return "no-events";
        if (!recent(now)) return "expired";
        if (problem != None) return "invalid";
        if (!mux) return "disconnected";
        if (mux == 2 || mux == 3) return hpd ? "dp" : "dp-hpd-low";
        return mux == 1 ? "usb" : "tunnel";
    }
    // This describes the last notification. Neither the mux lane count
    // nor the HPD level establishes link training, EDID or video output.
    template<class Print>
    int format(char *buf, size_t bytes, uint64_t now, Print print) const {
        if (!buf || !bytes) return 0;
        int n;
        if (!recent(now))
            n = print(buf, bytes, "alt=%s port=0 events=%u", state(now), events);
        else if (problem != None) {
            const char *why = problem == Mux ? "mux" : problem == Svid ? "svid" :
                              problem == Orientation ? "orientation" : problem == Assignment ? "pin" :
                              problem == Change ? "change" : problem == Frame ? "frame" : "irq";
            n = print(buf, bytes, "alt=invalid port=0 events=%u age_ms=%u reason=%s",
                      events, unsigned(now - received), why);
        } else {
            const char *direction = orientation == 0 ? "normal" : orientation == 1 ? "reverse" : "none";
            n = print(buf, bytes, "alt=%s port=0 events=%u age_ms=%u orientation=%s svid=%04x mux=%u "
                      "pin=%u hpd=%u irq_event=%u dp_mux_lanes=%u", state(now), events, unsigned(now-received),
                      direction, unsigned(svid), unsigned(mux), unsigned(pin), unsigned(hpd), unsigned(irq),
                      mux == 2 ? 4u : mux == 3 ? 2u : 0u);
        }
        if (n <= 0 || size_t(n) >= bytes) { buf[0] = 0; return 0; }
        return n;
    }
};
} // namespace nx_alt
