// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550, PMIC_RTR_ADSP_APPS owner 32780, port 0. Linux 6.18.66
// drivers/soc/qcom/pmic_glink_altmode.c. A PAN_ACK confirms receipt of
// a notification, not completion of HPD, AUX, link training or scanout.
#pragma once
#include "NxAltMode.h"

namespace nx_alt {
// Inspect owner 32780 before the port and notification filters. This history
// explains a quiet subscription without making a rejected frame routable.
// Keep only bounded header/DP fields. Never export a vendor ID or payload.
struct PanRx {
    enum Kind : uint8_t { Empty, Port0, Foreign, Legacy, Invalid, Unknown };
    uint32_t accepted=0, early=0, foreign=0, legacy=0, invalid=0, other=0;
    uint64_t at=0;
    Kind last=Empty;
    uint32_t type=0, length=0;
    uint16_t svid=0;
    int16_t op=-1, port=-1, orientation=-1, mux=-1, dpam=-1;

    static void count(uint32_t &n) { if (n!=UINT32_MAX) ++n; }
    // Called for the PAN owner only. The modern indication is a 32-byte
    // SC8280XP frame. The older 24-byte SC8180X event has no equivalent
    // SVID / pin evidence. Do not translate it to the modern format.
    Kind indication(const uint8_t *p, unsigned n, uint64_t now, bool subscribed) {
        at=now;
        length=n;
        type=n>=8 ? Sample::word(p+4) : 0;
        op=n>=9 ? int(p[8]) : -1;
        port=orientation=mux=dpam=-1;
        svid=0;
        if (n>=12 && op!=0x16 && op!=0x13) {
            count(other);
            return last=Unknown;
        }
        if (type!=2 || (op!=0x16 && op!=0x13) || n!=(op==0x16 ? 32u : 24u)) {
            count(invalid);
            return last=Invalid;
        }
        port=p[12];
        if (port) {
            count(foreign);
            return last=Foreign;
        }
        if (op==0x13) {
            count(legacy);
            return last=Legacy;
        }
        count(accepted);
        if (!subscribed) count(early);
        svid=uint16_t(Sample::word(p+8)>>16);
        orientation=p[13];
        mux=p[14];
        if (svid==0xff01) dpam=p[20];
        return last=Port0;
    }

    template<class Print>
    int format(char *buf, size_t bytes, uint64_t now, Print print) const {
        if (!buf || !bytes) return 0;
        const char *kind=last==Port0 ? "port0" : last==Foreign ? "foreign" :
                         last==Legacy ? "legacy" : last==Invalid ? "invalid" :
                         last==Unknown ? "other" : "none";
        const unsigned age=last!=Empty && now>=at && now-at<UINT32_MAX ? unsigned(now-at) : UINT32_MAX;
        const int n=print(buf,bytes,
            "pan_rx=1 port0=%u early=%u foreign=%u legacy=%u invalid=%u other=%u"
            " last=%s age_ms=%u op=%d type=%u bytes=%u port=%d orientation=%d mux=%d"
            " svid=%04x pin=%d hpd=%d irq=%d",
            accepted,early,foreign,legacy,invalid,other,kind,age,int(op),type,length,
            int(port),int(orientation),int(mux),unsigned(svid),
            dpam<0 ? -1 : dpam&63, dpam<0 ? -1 : (dpam>>6)&1, dpam<0 ? -1 : dpam>>7);
        if (n<=0 || size_t(n)>=bytes) {buf[0]=0; return 0;}
        return n;
    }
};

struct Subscription {
    enum State : unsigned { Off, Enabling, Listening, Failed };
    enum Error : unsigned { None, Link, Deadline, Send, Reply, Overflow };
    struct View {
        State state = Off;
        Error error = None;
        unsigned notices = 0, confirmed = 0;
        bool waiting = false;
        PanRx rx{};
        // Number of notifications before the explicit, single re-enable.
        // A successful 0x15 response never advances the event counter.
        unsigned refreshBase=0;
        const char *name() const {
            return state == Enabling ? "enabling" : state == Listening ? "listening" :
                   state == Failed ? "failed" : "off";
        }
    } view{};
    static constexpr unsigned owner = 32780, timeoutMs = 5000, capacity = 8;
    bool start(uint64_t now) {
        if (view.state != Off) return false;
        view.state = Enabling;
        since = last = now;
        return true;
    }
    // Only the PMIC worker calls this, once, on an already enabled
    // display. No transaction ID is present on the response. Never
    // replace a pending ACK or retry a packet which entered the FIFO.
    bool refresh(uint64_t now) {
        if (view.state!=Listening || view.error || view.waiting || view.refreshBase ||
            !view.notices || view.notices==UINT32_MAX || view.notices!=view.confirmed ||
            !check(now)) return false;
        view.refreshBase=view.notices;
        view.state=Enabling;
        since=now;
        return true;
    }
    // Only for an unsent request on the same worker pass. The original
    // subscription is still live and its entire ACK history survives.
    void unsent() {
        if (view.state!=Enabling || view.waiting) return;
        view.state=view.refreshBase ? Listening : Off;
        view.refreshBase=0;
    }
    bool active() const { return view.state == Enabling || view.state == Listening; }
    void disconnect() { if (active()) stop(Link); }
    // A corrupt port notification cannot earn an ACK. Retire the owner
    // rather than letting a later event pay an ambiguous ACK debt.
    void malformed() { if (active()) stop(Reply); }
    // Only for an exact port-0 notification accepted by Sample::observe.
    // Keep a count even for HPD low, safe mode and invalid mux assignments.
    // The peer can notify while the enable reply is still outstanding.
    void observed(uint64_t now) {
        if (!check(now) || (view.state == Enabling && !view.waiting)) return;
        if (view.notices == UINT32_MAX || view.notices - view.confirmed == capacity) {
            stop(Overflow);
            return;
        }
        arrivals[view.notices++ % capacity] = now;
    }
    // The reply has no transaction ID. A timeout, unsolicited response or
    // malformed reply retires this owner for the rest of this boot.
    bool response(const uint8_t *p, size_t n, uint64_t now) {
        if (!p || n < 12 || Sample::word(p) != owner || p[8] != 0x15) return false;
        if (view.state == Failed) return true;
        if (!active()) { stop(Reply); return true; }
        if (!check(now)) return true;
        if (!view.waiting || Sample::word(p+4) != 1 || Sample::word(p+8) != 0x15 ||
            !(n == 12 || (n == 16 && !Sample::word(p+12)))) {
            stop(Reply);
            return true;
        }
        view.waiting = false;
        if (view.state == Enabling) view.state = Listening;
        else ++view.confirmed;
        return true;
    }
    // Called after GLINK receive processing, never from a receive callback.
    // Backpressure means nothing was queued. Never repeat a queued request.
    template<class Submit>
    void tick(uint64_t now, Submit submit) {
        if (!check(now) || view.waiting) return;
        if (view.state == Listening && view.notices == view.confirmed) return;
        uint8_t packet[24] = {0x0c,0x80,0,0, 1,0,0,0, 0x15};
        packet[12] = view.state == Enabling ? 0x10 : 0x11; // PAN_EN(0), PAN_ACK(port 0)
        const int rc = submit(packet, unsigned(sizeof packet));
        if (!rc) view.waiting = true;
        else if (rc != -1) stop(Send);
    }
private:
    uint64_t since = 0, last = 0, arrivals[capacity]{};
    void stop(Error error) {
        view.state = Failed;
        view.waiting = false;
        view.error = error;
    }
    bool check(uint64_t now) {
        if (!active()) return false;
        if (now < last || (view.state == Enabling && now - since >= timeoutMs) ||
            (view.notices != view.confirmed && now - arrivals[view.confirmed % capacity] >= timeoutMs)) {
            stop(Deadline);
            return false;
        }
        last = now;
        return true;
    }
};
} // namespace nx_alt
