// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J ADSP service registry listener. Pure state and QMI bytes only.
// Linux v6.18 drivers/soc/qcom/{qcom_pdr_msg,pdr_interface,pmic_glink}.c
// and include/linux/soc/qcom/pdr.h. NX729J A17's service table assigns
// tms/servreg on both charger_pd and sensor_pd to instance 74. They
// require distinct client ports, listener state and indication ACKs.
#pragma once
#include "QcomQrtr.h"

namespace nx_battery {
enum class PdTarget { Charger, Sensor, Audio };
template<PdTarget target> struct PdListener {
    static constexpr uint32_t service = 0x42, instance = (74u << 8) | 1u;
    static constexpr uint32_t down = 0x0fffffff, up = 0x1fffffff, earlyDown = 0x2fffffff, uninit = 0x7fffffff;
    static constexpr uint64_t responseMs = 2000;
    struct Packet { uint8_t data[40]; uint32_t length; };

    // Use one object per QRTR session and a fresh local client port. Deliver
    // only DATA addressed to that port. A failed enqueue or a lost peer
    // (including BYE/DEL_SERVER) must call stop() before the next poll.
    bool begin(const QcomQrtr &router, unsigned adsp, unsigned battery, uint16_t transaction, uint64_t now, Packet &out) {
        out.length = 0;
        if (adsp != 2 || battery != (target==PdTarget::Charger ? 1u : 2u) ||
            bound || stopped || !transaction || !router.hello_received ||
            router.remote_count > QCOM_QRTR_MAX_REMOTE) return false;
        int match = -1;
        for (uint32_t i = 0; i < router.remote_count; ++i) {
            const auto &r = router.remote[i];
            if (r.service != service || r.instance != instance) continue;
            if (match >= 0 || r.node == QCOM_QRTR_NODE_BROADCAST || !r.port || r.port == QCOM_QRTR_PORT_CTRL)
                return false;
            match = int(i);
        }
        if (match < 0) return false;
        node = router.remote[match].node;
        port = router.remote[match].port;
        bound = true;
        registeredAt = last = now;
        listenerTx = sequence = transaction;
        encode(out, transaction, false, 0);
        return true;
    }
    uint32_t peerNode() const { return node; }
    uint32_t peerPort() const { return port; }
    bool failed() const { return stopped; }
    bool ackOutstanding() const { return ackPending; }
    // For passive domain diagnostics only. A missing optional CURRENT
    // field is not an explicit DOWN. Do not publish an unconfirmed edge.
    uint32_t observation() const {
        return registered && !stopped && !ackPending && currentSeen ? state : 0;
    }
    void stop() { stopped = true; }
    unsigned outages() const { return losses; }
    bool ready(uint64_t now) {
        if (bound && (now < last || (!registered && now - registeredAt >= responseMs) ||
                      (ackPending && now - ackAt >= responseMs))) stop();
        last = now;
        return bound && !stopped && registered && state == up && confirmed;
    }

    // True for a matched response or indication. Only indications return
    // an ACK. No PMIC property, subscription or charging command is sent.
    bool receive(uint64_t now, uint32_t fromNode, uint32_t fromPort, const uint8_t *data, uint32_t length, Packet &ack) {
        ack.length = 0;
        ready(now);
        if (!bound || stopped || fromNode != node || fromPort != port || !data || length > 128) return false;
        QcomQmiMessage m = {};
        if (qcom_qmi_parse(data, length, &m) || m.length + QCOM_QMI_HEADER != length) return false;
        Fields fields = {};
        if (!decode(m, fields)) return false;
        if (m.type == QCOM_QMI_RESPONSE) {
            const bool listener = m.message == 0x20 && !registered && m.transaction == listenerTx;
            const bool receipt = m.message == 0x23 && ackPending && m.transaction == ackTx;
            if ((!listener && !receipt) || fields.first || fields.third || !fields.second ||
                fields.secondLength != 4 || (receipt && fields.current)) return false;
            if (word(fields.second)) { stop(); return true; } // result or error nonzero
            if (listener) {
                registered = true;
                // A state change can precede the reply carrying the initial snapshot.
                if (!seen && fields.current) {
                    state = word(fields.current);
                    currentSeen = true;
                    confirmed = state == up;
                }
            } else {
                ackPending = false;
                confirmed = state == up;
            }
            return true;
        }
        if (m.type != QCOM_QMI_INDICATION || m.message != 0x22 || !fields.first || !fields.second ||
            !fields.third || fields.current || fields.secondLength != pathLength) return false;
        for (unsigned i = 0; i < pathLength; ++i) if (fields.second[i] != path[i]) return false;
        const uint32_t next = word(fields.first);
        const uint16_t id = half(fields.third);
        if (seen) {
            const uint16_t delta = uint16_t(id - indication);
            if (!delta && next == state) {
                // A reliable sensor client already queued or completed
                // this exact acknowledgement. Do not generate another
                // response with an already retired transaction number.
                if (target!=PdTarget::Charger) return true;
                // Repeat the same ACK without extending the original deadline.
                encode(ack, ackTx, true, id);
                return true;
            }
            // A conflicting duplicate or ambiguous order cannot prove UP.
            // Restrict this one-shot session to forward 16-bit serials.
            if (!delta || delta >= 0x8000u) { stop(); return false; }
        }
        if (sequence == UINT16_MAX) { stop(); return false; }
        if (state == up && next != up) ++losses;
        if (next != up) confirmed = false;
        state = next;
        indication = id;
        currentSeen = seen = ackPending = true;
        ackTx = ++sequence;
        ackAt = now;
        encode(ack, ackTx, true, id);
        return true;
    }

private:
    static constexpr char charger[] = "msm/adsp/charger_pd";
    static constexpr char sensor[] = "msm/adsp/sensor_pd";
    static constexpr char audio[] = "msm/adsp/audio_pd";
    static constexpr const char *path = target==PdTarget::Sensor ? sensor :
                                        target==PdTarget::Audio ? audio : charger;
    static constexpr unsigned pathLength = (target==PdTarget::Sensor ? sizeof sensor :
                                            target==PdTarget::Audio ? sizeof audio : sizeof charger) - 1;
    uint32_t node = 0, port = 0, state = uninit;
    uint64_t last = 0, registeredAt = 0, ackAt = 0;
    uint16_t listenerTx = 0, sequence = 0, ackTx = 0, indication = 0;
    unsigned losses = 0;
    bool bound = false, stopped = false, registered = false, seen = false, confirmed = false, ackPending = false, currentSeen = false;
    struct Fields {
        const uint8_t *first, *second, *third, *current;
        uint16_t secondLength;
    };
    static uint16_t half(const uint8_t *p) { return uint16_t(p[0] | unsigned(p[1]) << 8); }
    static uint32_t word(const uint8_t *p) { return half(p) | uint32_t(half(p + 2)) << 16; }
    static void put(uint8_t *p, uint16_t n) { p[0] = uint8_t(n); p[1] = uint8_t(n >> 8); }
    static void encode(Packet &out, uint16_t tx, bool isAck, uint16_t id) {
        static_assert(QCOM_QMI_HEADER + 8 + pathLength <= sizeof out.data, "servreg packet too small");
        uint8_t *p = out.data;
        p[0] = QCOM_QMI_REQUEST;
        put(p + 1, tx); put(p + 3, isAck ? 0x23 : 0x20);
        unsigned at = QCOM_QMI_HEADER;
        if (!isAck) { p[at++] = 1; put(p + at, 1); at += 2; p[at++] = 1; }
        p[at++] = isAck ? 1 : 2;
        put(p + at, pathLength); at += 2;
        for (unsigned i = 0; i < pathLength; ++i) p[at++] = uint8_t(path[i]);
        if (isAck) { p[at++] = 2; put(p + at, 2); at += 2; put(p + at, id); at += 2; }
        put(p + 5, uint16_t(at - QCOM_QMI_HEADER));
        out.length = at;
    }
    static bool decode(const QcomQmiMessage &m, Fields &f) {
        for (unsigned pos = 0; pos < m.length;) {
            if (m.length - pos < 3) return false;
            const uint8_t *p = m.tlvs + pos;
            const uint16_t length = half(p + 1);
            pos += 3;
            if (length > m.length - pos) return false;
            switch (p[0]) {
            case 1: if (f.first || length != 4) return false; f.first = p + 3; break;
            case 2: if (f.second) return false; f.second = p + 3; f.secondLength = length; break;
            case 3: if (f.third || length != 2) return false; f.third = p + 3; break;
            case 0x10: if (f.current || length != 4) return false; f.current = p + 3; break;
            default: return false;
            }
            pos += length;
        }
        return true;
    }
};
using ChargerPd = PdListener<PdTarget::Charger>;
using SensorPd = PdListener<PdTarget::Sensor>;
using AudioPd = PdListener<PdTarget::Audio>;
} // namespace nx_battery
