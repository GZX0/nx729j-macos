// SPDX-License-Identifier: BSD-2-Clause-Patent
// No drivers or hardware. The real QRTR and GLINK C cores carry synthetic
// service announcements, QMI messages and PMIC GETs in memory.
#include "../package/NxBatterySession.h"
#include <assert.h>
#include <string.h>

namespace {
using namespace nx_battery;
using Packet = ChargerPd::Packet;
constexpr uint8_t listener[] = {
    0, 1, 0, 0x20, 0, 26, 0, 1, 1, 0, 1, 2, 19, 0,
    'm','s','m','/','a','d','s','p','/','c','h','a','r','g','e','r','_','p','d'
};
constexpr uint8_t receipt[] = {
    0, 2, 0, 0x23, 0, 27, 0, 1, 19, 0,
    'm','s','m','/','a','d','s','p','/','c','h','a','r','g','e','r','_','p','d',
    2, 2, 0, 0x34, 0x12
};
constexpr uint8_t initialUp[] = {
    2, 1, 0, 0x20, 0, 14, 0, 2, 4, 0, 0, 0, 0, 0, 0x10, 4, 0, 255, 255, 255, 0x1f
};
constexpr uint8_t upEvent[] = {
    4, 0, 0, 0x22, 0, 34, 0, 1, 4, 0, 255, 255, 255, 0x1f, 2, 19, 0,
    'm','s','m','/','a','d','s','p','/','c','h','a','r','g','e','r','_','p','d',
    3, 2, 0, 0x34, 0x12
};
constexpr uint8_t ackOk[] = {2, 2, 0, 0x23, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0};
constexpr uint8_t noState[] = {2, 1, 0, 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0};

// A two-node router. The other notifier (instance 76) is discovered first.
struct Registry {
    QcomQrtr host{}, dsp{};
    ChargerPd pd{};
    Packet output{};
    uint64_t now = 0;
    bool handled = false;
    static int deliver(void *to, const uint8_t *data, uint32_t size) {
        return qcom_qrtr_receive(static_cast<QcomQrtr *>(to), data, size);
    }
    static void receive(void *ctx, QcomQrtr *, uint32_t local, uint32_t node, uint32_t port,
                        const uint8_t *data, uint32_t size) {
        auto &r = *static_cast<Registry *>(ctx);
        assert(local == 9);
        r.handled = r.pd.receive(r.now, node, port, data, size, r.output);
    }
    Registry() {
        qcom_qrtr_init(&host, 1, deliver, &dsp);
        qcom_qrtr_init(&dsp, 2, deliver, &host);
        qcom_qrtr_set_data_hook(&host, receive, this);
        assert(!qcom_qrtr_add_service(&dsp, 0x42, 0x4c01, 17, nullptr, nullptr));
        assert(!qcom_qrtr_add_service(&dsp, 0x42, 0x4a01, 21, nullptr, nullptr));
        // The in-memory transport is synchronous. The peer has already sent
        // its HELLO, so the host's HELLO only needs to elicit the server list.
        host.hello_received = dsp.hello_sent = 1;
        qcom_qrtr_start(&host);
        assert(host.remote_count == 2);
    }
    void begin() {
        assert(pd.begin(host, 2, 1, 1, now, output));
        assert(output.length == sizeof listener && !memcmp(output.data, listener, sizeof listener));
        assert(pd.peerNode() == 2 && pd.peerPort() == 21 && !pd.ready(now));
    }
    bool input(const uint8_t *data, uint32_t length, unsigned port = 21) {
        handled = false;
        assert(!qcom_qrtr_send_data(&dsp, port, 1, 9, data, length));
        return handled;
    }
    template<unsigned N> bool message(const uint8_t (&data)[N]) { return input(data, N); }
    void event(uint8_t high, uint16_t id) {
        uint8_t frame[sizeof upEvent];
        memcpy(frame, upEvent, sizeof frame);
        frame[13] = high;
        frame[39] = uint8_t(id); frame[40] = uint8_t(id >> 8);
        assert(message(frame) && output.length == sizeof receipt);
    }
    void ack(unsigned transaction) {
        uint8_t frame[sizeof ackOk];
        memcpy(frame, ackOk, sizeof frame);
        frame[1] = uint8_t(transaction);
        assert(message(frame) && !output.length);
    }
};

void registryTests() {
    Registry r;
    for (unsigned adsp = 0; adsp <= 3; ++adsp) {
        for (unsigned battery = 0; battery <= 2; ++battery) {
            if (adsp == 2 && battery == 1) continue;
            Sample disabled;
            assert(!disabled.begin(adsp, battery, 0));
            assert(!r.pd.begin(r.host, adsp, battery, 1, 0, r.output) && !r.output.length);
        }
    }
    auto &peer = r.host.remote[1];
    peer.instance = 0x4a02;
    assert(!r.pd.begin(r.host, 2, 1, 1, 0, r.output));
    peer.instance = 0x4a01;
    r.host.remote[0].instance = peer.instance;
    assert(!r.pd.begin(r.host, 2, 1, 1, 0, r.output));
    r.host.remote[0].instance = 0x4c01;
    r.begin();
    assert(!r.input(initialUp, sizeof initialUp, 17));
    assert(!r.pd.receive(0, 3, 21, initialUp, sizeof initialUp, r.output));
    for (unsigned length = 0; length < sizeof initialUp; ++length) assert(!r.input(initialUp, length));
    for (unsigned length = 0; length < sizeof upEvent; ++length) assert(!r.input(upEvent, length));
    uint8_t bad[sizeof upEvent + 7];
    memcpy(bad, initialUp, sizeof initialUp);
    bad[1] = 2; // another registration
    assert(!r.input(bad, sizeof initialUp));
    memcpy(bad, initialUp, sizeof initialUp);
    memcpy(bad + sizeof initialUp, initialUp + 14, 7);
    bad[5] += 7; // duplicate state TLV
    assert(!r.input(bad, sizeof initialUp + 7));
    memcpy(bad, upEvent, sizeof upEvent);
    bad[17] = 'x';
    assert(!r.input(bad, sizeof upEvent));
    bad[17] = 'm'; bad[15] = 255;
    assert(!r.input(bad, sizeof upEvent));
    assert(!r.pd.ready(0) && !r.output.length);

    // A DOWN indication is newer than the listener's initial UP snapshot.
    r.event(0x0f, 0x1234);
    assert(!memcmp(r.output.data, receipt, sizeof receipt));
    assert(r.message(initialUp) && !r.pd.ready(0));
    r.ack(2);
    assert(!r.pd.ready(0));
    r.event(0x1f, 0x1235);
    assert(!r.pd.ready(0) && !r.message(ackOk)); // wrong ACK transaction
    r.ack(3);
    assert(r.pd.ready(0));
    r.event(0x1f, 0x1235); // duplicate, no new transaction
    assert(r.output.data[1] == 3 && r.pd.ready(0));
    r.event(0x2f, 0x1236);
    assert(!r.pd.ready(0) && r.pd.outages() == 1);
    assert(!r.message(upEvent) && r.pd.failed()); // earlier UP
    Registry wrapped;
    wrapped.begin();
    assert(wrapped.message(noState) && !wrapped.pd.ready(0));
    wrapped.event(0x0f, 65535);
    wrapped.event(0x1f, 0);
    assert(!wrapped.message(ackOk));
    wrapped.ack(3);
    assert(wrapped.pd.ready(0));
    Registry denied;
    denied.begin();
    memcpy(bad, initialUp, sizeof initialUp); bad[10] = 1;
    assert(denied.input(bad, sizeof initialUp) && denied.pd.failed() && !denied.pd.ready(0));
    Registry lost;
    lost.begin();
    assert(!lost.pd.ready(2000) && lost.pd.failed());
    lost.now = 2001;
    assert(!lost.message(initialUp));
    Registry noAck;
    noAck.begin();
    assert(noAck.message(noState) && noAck.message(upEvent));
    noAck.now = 1999;
    assert(noAck.message(upEvent) && !noAck.pd.ready(2000) && noAck.pd.failed());
}

struct Fifo {
    uint32_t head = 0, tail = 0;
    uint8_t storage[1024] = {};
    QcomGlinkFifo view() { return {&head, &tail, storage, sizeof storage}; }
};
struct Harness : Registry {
    Sample sample{};
    Probe probe{};
    QcomGlink apps{}, remote{};
    Fifo out, in;
    QcomGlinkChannel *pmic = nullptr;
    uint8_t storage[64] = {};
    unsigned gets = 0;
    static void rx(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t n) {
        auto &s = *static_cast<Harness *>(ctx);
        uint8_t want[24];
        assert(s.gets < 2 && n == sizeof want);
        assert(request(s.gets ? Query::UsbOnline : Query::Capacity, want, n));
        assert(!memcmp(data, want, n));
        ++s.gets;
    }
    Harness() {
        qcom_glink_init(&apps, out.view(), in.view(), nullptr, nullptr);
        qcom_glink_init(&remote, in.view(), out.view(), nullptr, nullptr);
        assert(probe.start(apps, 2, 1) && sample.begin(2, 1, now));
        const QcomGlinkClient callbacks = {nullptr, rx};
        pmic = qcom_glink_channel(&remote, "PMIC_RTR_ADSP_APPS", sizeof storage, 1, storage, &callbacks, this, 1);
        assert(pmic);
        begin();
        pump();
        assert(pmic->up && !gets && probe.phase == Probe::NeedCapacity);
    }
    Sample::View view() { return sample.poll(now, pd, apps.channel[0].up && !apps.broken, probe); }
    void pump() {
        for (unsigned i = 0; i < 12; ++i) {
            view();
            assert(qcom_glink_poll(&apps) >= 0);
            if (view().maySend) { probe.step(apps); view(); }
            assert(qcom_glink_poll(&remote) >= 0);
        }
    }
    void startGets() {
        assert(message(initialUp));
        pump();
        assert(gets == 1 && view().phase == Sample::AwaitCapacity);
    }
    void replyFromDsp(bool usb, uint32_t raw) {
        uint8_t packet[24] = {0x0a, 0x80, 0, 0, 1};
        packet[8] = usb ? 0x32 : 0x30;
        packet[12] = usb ? 0 : 4;
        for (unsigned i = 0; i < 4; ++i) packet[16 + i] = uint8_t(raw >> (8 * i));
        assert(!qcom_glink_send(&remote, pmic, packet, sizeof packet));
        pump();
    }
};
void sampleTests() {
    Harness s;
    assert(s.message(noState));
    s.now = 100;
    s.event(0x1f, 0x1234);
    s.pump();
    assert(!s.gets && s.view().capacity == -1);
    s.ack(2); s.pump();
    s.replyFromDsp(true, 1);
    s.replyFromDsp(false, 10001);
    assert(s.gets == 1 && s.view().capacity == -1 && s.view().usbOnline == -1);
    s.replyFromDsp(false, 5099);
    assert(s.gets == 2 && s.view().capacity == 50 && s.view().usbOnline == -1);
    s.replyFromDsp(true, 1);
    assert(s.view().phase == Sample::Complete && s.view().usbOnline == 1);
    s.now += Sample::validityMs;
    assert(s.view().phase == Sample::Expired && s.view().capacity == -1 && s.view().usbOnline == -1);

    Harness late;
    late.startGets();
    late.now = Sample::requestMs;
    late.replyFromDsp(false, 4400);
    assert(late.probe.capacity == 44 && late.view().capacity == -1 && late.gets == 1);
    Harness partial;
    partial.startGets();
    partial.replyFromDsp(false, 0);
    partial.now = Sample::requestMs;
    partial.replyFromDsp(true, 1);
    assert(partial.view().phase == Sample::CapacityOnly && partial.view().capacity == 0 && partial.view().usbOnline == -1);
    partial.apps.channel[0].up = 0;
    assert(partial.view().capacity == -1);

    Harness changed;
    changed.startGets();
    changed.replyFromDsp(false, 9900);
    changed.replyFromDsp(true, 0);
    changed.event(0x0f, 1); changed.ack(2);
    changed.event(0x1f, 2); changed.ack(3);
    assert(changed.pd.ready(0) && changed.view().capacity == -1); // outage during a single poll
    Harness lost;
    lost.startGets();
    lost.replyFromDsp(false, 10000);
    lost.pd.stop();
    assert(lost.view().capacity == -1);
    Harness absent;
    assert(absent.message(noState));
    absent.now = Sample::discoveryMs;
    assert(absent.view().phase == Sample::Stopped && !absent.gets);
}
uint64_t tick = 0;
uint64_t timeMs() { return tick; }

// Exercise the same session object and both transport callbacks used by XNU.
struct Integration : Registry {
    Session live{};
    Fifo out, in;
    QcomGlink apps{}, remote{};
    QcomGlinkChannel *pmic;
    uint8_t storage[64] = {};
    unsigned messages = 0, gets = 0;
    static void requestPd(void *ctx, QcomQrtr *, uint32_t local, uint32_t node, uint32_t port,
                          const uint8_t *data, uint32_t length) {
        auto &s = *static_cast<Integration *>(ctx);
        assert(local == 21 && node == 1 && port == Session::client);
        if (!s.messages) assert(length == sizeof listener && !memcmp(data, listener, length));
        else assert(length == sizeof receipt && !memcmp(data, receipt, length));
        ++s.messages;
    }
    static void get(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t n) {
        auto &s = *static_cast<Integration *>(ctx);
        uint8_t want[24];
        assert(s.gets < 2 && n == sizeof want);
        assert(request(s.gets ? Query::UsbOnline : Query::Capacity, want, n));
        assert(!memcmp(data, want, n));
        ++s.gets;
    }
    Integration() {
        tick = 0;
        dsp.local[1].context = this;
        dsp.local[1].receive = requestPd;
        qcom_glink_init(&apps, out.view(), in.view(), nullptr, nullptr);
        qcom_glink_init(&remote, in.view(), out.view(), nullptr, nullptr);
        assert(!live.start(apps, &host, timeMs, 2, 1)); // occupied hook
        assert(host.data_hook == Registry::receive);
        qcom_qrtr_set_data_hook(&host, nullptr, nullptr);
        assert(!live.start(apps, &host, timeMs, 3, 1) && !live.timed());
        assert(live.start(apps, &host, timeMs, 2, 1) && !host.local_count);
        const QcomGlinkClient callbacks = {nullptr, get};
        pmic = qcom_glink_channel(&remote, "PMIC_RTR_ADSP_APPS", sizeof storage, 1, storage, &callbacks, this, 1);
        pump();
        assert(messages == 1 && live.timed() && pmic && pmic->up && !gets);
    }
    void pump() {
        for (unsigned i = 0; i < 12; ++i) {
            live.poll(apps, false);
            assert(qcom_glink_poll(&apps) >= 0);
            live.poll(apps, true);
            assert(qcom_glink_poll(&remote) >= 0);
        }
    }
    template<unsigned N> void notify(const uint8_t (&data)[N], unsigned to = Session::client) {
        assert(!qcom_qrtr_send_data(&dsp, 21, 1, to, data, N));
        pump();
    }
};
void integrationTests() {
    Integration s;
    s.notify(initialUp, Session::client+1);
    s.notify(noState);
    s.notify(upEvent);
    assert(!s.gets && s.messages == 2);
    s.notify(ackOk);
    assert(s.gets == 1);
    uint8_t reply[24] = {0x0a, 0x80, 0, 0, 1, 0, 0, 0, 0x30, 0, 0, 0, 4, 0, 0, 0, 0xeb, 0x13};
    assert(!qcom_glink_send(&s.remote, s.pmic, reply, sizeof reply));
    s.pump();
    assert(s.gets == 2 && s.live.report.capacity == 50 && s.live.report.usbOnline == -1);
    reply[8] = 0x32; reply[12] = 0; reply[16] = 1; reply[17] = 0;
    assert(!qcom_glink_send(&s.remote, s.pmic, reply, sizeof reply));
    s.pump();
    assert(s.live.report.phase == Sample::Complete && s.live.report.usbOnline == 1);
    s.host.service_hook(s.host.service_hook_context, &s.host, 0x42, 0x4a01, 2, 21, 0);
    s.pump();
    assert(!s.live.timed() && s.live.report.capacity == -1 && s.live.report.usbOnline == -1);
    Integration silent;
    tick = 2000;
    silent.notify(initialUp);
    assert(!silent.gets && !silent.live.timed());
    Integration error;
    error.host.send = [](void *, const uint8_t *, uint32_t) { return -1; };
    error.notify(upEvent);
    assert(!error.gets && !error.live.timed());
}
} // namespace

int main() {
    registryTests();
    sampleTests();
    integrationTests();
}
