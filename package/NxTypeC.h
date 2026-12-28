// SPDX-License-Identifier: BSD-2-Clause-Patent
// One live Type-C observation. No port commands, USB controller accesses,
// GPIO direction changes, regulator votes, or reuse of cached PMIC data.
#pragma once
#include "NxUsbObserver.h"
#include "NxUsbSense.h"

namespace nx_port_live {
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
    bool ucsiValid = false;
    uint32_t ucsi = 0;
};

// Linux v6.18 drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c:47-59,
// 376-441. Report the PMIC CC indication, not the state of the USB/DP mux.
// The full NX729J Linux tree uses GPIO11 for mux orientation. We do not
// configure that pin or assume its firmware pinmux here.
inline Status decode(const nx_usb::Sense &s) {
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
        r.cc = r.power = r.data = "none";
        r.vbus = "absent";
        return r;
    }
    constexpr uint32_t attached = 1, cc2 = 2, debounce = 8, error = 16, detected = 32, source = 64;
    if ((s.misc & (attached | debounce)) != (attached | debounce)) return r;
    if (s.misc & error) {
        r.vbus = "error";
        return r;
    }
    if ((s.misc & detected) && (!s.sm || (s.sm & 0xc0))) return r;
    if (!(s.misc & source) && nx_usb::portSignal(s) != nx_usb::PortSignal::Sink5V) return r;
    r.attach = Status::Attached;
    r.cc = (s.misc & cc2) ? "cc2" : "cc1";
    r.power = (s.misc & source) ? "source" : "sink";
    // VBUS_DETECT is not a voltage measurement or authorization to source.
    if (s.misc & detected) r.vbus = "present";
    else if ((s.sm & 0xe0) == 0xc0) r.vbus = "absent";
    return r;
}

// Caller owns the mappings. One bounded attempt using the same observer
// lease as the startup USB and charger samplers. A timeout retires the
// observer rather than risking collision with an outstanding command.
template<class Read>
inline Status sample(const br_arbiter &arb, Read read) {
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) {
        Status r{};
        r.state = -8;
        return r;
    }
    return decode(nx_usb::sensePort(arb, [&](int apid, uint8_t reg, uint8_t *value) {
        const int rc = read(apid, reg, value);
        if (rc == 1) guard.poison();
        return rc;
    }));
}

// Optional snapshots from qcom_ucsi_connection and sheng_dp_is_active.
// QcomDwc3@7c13943 QcomUcsi.h ucsi_apply_conn_status, connector 1.
// A PD power role alone cannot determine a data role. Even a UCSI host
// role does not establish that the xHCI stack has enumerated a device.
inline void link(Status &r, bool valid, uint32_t ucsi, bool dpActive) {
    r.ucsiValid = valid;
    r.ucsi = valid ? ucsi : 0;
    r.dp = dpActive ? "active" : "inactive"; // local driver only, not sink presence
    r.data = r.attach == Status::Detached ? "none" : "unknown";
    if (!valid || r.state != 2 || r.attach != Status::Attached ||
        !(ucsi & (1u << 19)) || !(ucsi & (1u << 21)) ||
        bool(ucsi & (1u << 20)) != bool(r.raw.misc & 64u)) return;
    const unsigned partner = ucsi >> 29;
    if (partner == 1) r.data = "device"; // DFP partner
    if (partner == 2 || partner == 4) r.data = "host"; // UFP or cable + UFP
}

// Print has snprintf semantics. Do not publish truncated or stale results.
template<class Print>
inline int format(char *buf, unsigned capacity, const Status &s, Print print) {
    if (!buf || !capacity) return -1;
    const char *attach = s.attach == Status::Attached ? "yes" :
                         s.attach == Status::Detached ? "no" : "unknown";
    const int n = print(buf, capacity,
        "typec st=%d attached=%s cc=%s power=%s vbus=%s data=%s dp=%s ucsi=%u/%08x "
        "model=%04x kind=%04x sink=%02x sm=%02x misc=%02x",
        s.state, attach, s.cc, s.power, s.vbus, s.data, s.dp, unsigned(s.ucsiValid),
        s.ucsi, s.raw.model, s.raw.kind, s.raw.sink, s.raw.sm, s.raw.misc);
    if (n < 0 || unsigned(n) >= capacity) {
        buf[0] = 0;
        return -1;
    }
    return n;
}
} // namespace nx_port_live
