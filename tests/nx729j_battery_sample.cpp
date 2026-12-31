// SPDX-License-Identifier: BSD-2-Clause-Patent
// No drivers or hardware. The real QRTR and GLINK C cores carry synthetic
// service announcements, QMI messages and PMIC GETs in memory.
#include "../package/NxBatterySession.h"
#include "../package/NxBatteryState.h"
#include "nx729j_ssc_wire.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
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
constexpr uint8_t sensorEvent[] = {
    4, 0, 0, 0x22, 0, 33, 0, 1, 4, 0, 255, 255, 255, 0x1f, 2, 18, 0,
    'm','s','m','/','a','d','s','p','/','s','e','n','s','o','r','_','p','d',
    3, 2, 0, 0x34, 0x12
};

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
        if (!length) {
            // Empty QRTR DATA is invalid on the wire. Exercise the original
            // zero-length QMI negative case separately at the callback.
            assert(qcom_qrtr_send_data(&dsp, port, 1, 9, data, length) == -1);
            receive(this, &host, 9, dsp.local_node, port, data, length);
        } else {
            assert(!qcom_qrtr_send_data(&dsp, port, 1, 9, data, length));
        }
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
        for (unsigned battery = 0; battery <= 3; ++battery) {
            if (adsp == 2 && battery == 1) continue;
            Sample disabled;
            assert(disabled.begin(adsp, battery, 0) == (adsp == 2 && battery == 2));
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
    uint8_t storage[4096] = {};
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
    assert(s.gets == 2 && s.view().capacity == 51 && s.view().usbOnline == -1);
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
static bool crossDeadline;
uint64_t timeMs() {
    if (crossDeadline) { crossDeadline=false; return tick++; }
    return tick;
}

// Exercise the same session object and both transport callbacks used by XNU.
struct Integration : Registry {
    Session live{};
    uint8_t connectorPacket[64]{};
    unsigned connectorPackets=0, connectorBytes=0;
    unsigned inputs=0, lastInput=0;
    unsigned powerReads=0, powerOp=0, powerId=0;
    unsigned enables=0, acks=0;
    bool expectRefresh=false;
    Fifo out, in;
    QcomGlink apps{}, remote{};
    QcomGlinkChannel *pmic;
    uint8_t storage[64] = {};
    unsigned messages = 0, gets = 0, mode;
    unsigned sensorsOpened=0, sensorsAck=0;
    unsigned sensorRound=0;
    template<unsigned N> void notifySensor(const uint8_t (&frame)[N],unsigned source=21) {
        assert(!qcom_qrtr_send_data(&dsp,source,1,0x5209+sensorRound*16,frame,N));
    }
    void domainEvent(unsigned high,unsigned id=0x1234) {
        uint8_t frame[sizeof sensorEvent];
        memcpy(frame,sensorEvent,sizeof frame);
        frame[13]=uint8_t(high);
        frame[38]=uint8_t(id);
        frame[39]=uint8_t(id>>8);
        notifySensor(frame);
    }
    static void requestPd(void *ctx, QcomQrtr *, uint32_t local, uint32_t node, uint32_t port,
                          const uint8_t *data, uint32_t length) {
        auto &s = *static_cast<Integration *>(ctx);
        if (port==0x5209+s.sensorRound*16) {
            assert(local==21 && node==1 && s.mode==2 && length>=7 && !data[0]);
            if (data[3]==0x20) {
                assert(s.sensorsOpened==s.sensorRound && length==32 && data[5]==25 && data[1]==1 &&
                       !memcmp(data+7,listener+7,5) && data[12]==18 && !data[13] &&
                       !memcmp(data+14,"msm/adsp/sensor_pd",18));
                ++s.sensorsOpened;
            } else {
                assert(s.sensorsOpened==s.sensorRound+1 && length==33 && data[3]==0x23 && data[5]==26 &&
                       data[7]==1 && data[8]==18 && !data[9] && !memcmp(data+10,"msm/adsp/sensor_pd",18) &&
                       data[28]==2 && data[29]==2 && !data[30] && data[31]==0x34 && data[32]==0x12);
                ++s.sensorsAck;
            }
            return;
        }
        assert(local == 21 && node == 1 && port == Session::client);
        if (!s.messages) assert(length == sizeof listener && !memcmp(data, listener, length));
        else assert(length == sizeof receipt && !memcmp(data, receipt, length));
        ++s.messages;
    }
    static void get(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t n) {
        auto &s = *static_cast<Integration *>(ctx);
        if (n && data[0]==0x0c) {
            uint8_t expected[24]={0x0c,0x80,0,0,1,0,0,0,0x15};
            expected[12]=s.enables && !s.expectRefresh ? 0x11 : 0x10;
            assert(s.mode==2 && n==24 && !memcmp(data,expected,n));
            if (expected[12]==0x11) ++s.acks;
            else { ++s.enables; s.expectRefresh=false; }
            return;
        }
        if (n && data[0]==0x0b) {
            assert(n==12 || n==64);
            memcpy(s.connectorPacket,data,n);
            ++s.connectorPackets;
            s.connectorBytes=n;
            return;
        }
        constexpr uint8_t properties[] = {4, 0, 0, 7, 9, 12};
        uint8_t want[24] = {0x0a, 0x80, 0, 0, 1};
        assert((s.mode == 2 || s.gets < 2) && n == sizeof want);
        if ((data[8]==0x30 && (data[16]==15 || (data[16]>=32 && data[16]<=35))) ||
            (data[8]==0x32 && (data[16]==10 || data[16]==11 || data[16]==15))) {
            want[8]=data[8]; want[16]=data[16];
            assert(s.mode==2 && s.gets && !(s.gets%6) && !memcmp(data,want,n));
            ++s.powerReads; s.powerOp=data[8]; s.powerId=data[16];
            return;
        }
        if (data[8] == 0x32 && (data[16] == 1 || data[16] == 3)) {
            want[8] = 0x32;
            want[16] = data[16];
            assert(s.mode == 2 && !memcmp(data, want, n));
            ++s.inputs;
            s.lastInput = data[16];
            return;
        }
        want[8] = s.gets % 6 == 1 ? 0x32 : 0x30;
        want[16] = properties[s.gets % 6];
        assert(!memcmp(data, want, n));
        ++s.gets;
    }
    explicit Integration(unsigned battery = 1) : mode(battery) {
        tick = 0;
        dsp.local[1].context = this;
        dsp.local[1].receive = requestPd;
        qcom_glink_init(&apps, out.view(), in.view(), nullptr, nullptr);
        qcom_glink_init(&remote, in.view(), out.view(), nullptr, nullptr);
        assert(!live.start(apps, &host, timeMs, 2, battery)); // occupied hook
        assert(host.data_hook == Registry::receive);
        qcom_qrtr_set_data_hook(&host, nullptr, nullptr);
        assert(!live.start(apps, &host, timeMs, 3, battery) && !live.timed());
        assert(!live.start(apps, &host, timeMs, 2, 3) && !live.timed());
        assert(live.start(apps, &host, timeMs, 2, battery) && !host.local_count);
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
    void property(uint8_t id, int32_t value, bool usb = false, bool drain = true) {
        uint8_t packet[24] = {0x0a, 0x80, 0, 0, 1};
        packet[8] = usb ? 0x32 : 0x30;
        packet[12] = id;
        for (unsigned i = 0; i < 4; ++i) packet[16 + i] = uint8_t(uint32_t(value) >> (8 * i));
        assert(!qcom_glink_send(&remote, pmic, packet, sizeof packet));
        if (drain) pump();
    }
    void replyRound() {
        property(4, 5099); property(0, 1, true); property(0, 3);
        property(7, 3980000); property(9, -120000); property(12, 2325);
    }
    void taper(int ua, int cap=9800, int online=1, int status=1, int uv=8700000, int temp=3230) {
        property(4,cap); property(0,online,true); property(0,status);
        property(7,uv); property(9,ua); property(12,temp);
    }
    void complete() {
        replyRound();
        assert(live.report.phase == Sample::Complete);
        auto r = Reading::capture(live.report);
        assert(r.publishable() && r.usb && !r.charging() && r.percent == 51);
        assert(r.millivolts() == 3980 && r.milliamps() == -120 && r.deciC == 233);
        assert(r.fresh(r.sampledMs + Sample::validityMs - 1, Sample::validityMs).publishable());
        const auto old = r.fresh(r.sampledMs + Sample::validityMs, Sample::validityMs);
        assert(!old.publishable() && old.phase == Sample::Expired && old.percent == -1 && old.usb == -1);
        // The PMIC can keep USB online both while bypassing a full pack
        // and while discharging. Validate the signed current independently.
        r.ua = 0;
        assert(r.publishable() && !r.charging() && r.milliamps() == 0);
        r.status = 2; r.ua = -188000; r.uv = 8840000;
        assert(r.publishable() && !r.charging() && r.milliamps() == -188);
        r.status = 1;
        assert(!r.publishable() && r.ua == -188000); // unplugged between GETs
        r.ua = -1000;
        assert(!r.publishable());
        r.ua = -999;
        assert(r.publishable() && r.milliamps() == 0);
        r.status = 2; r.ua = 1000;
        assert(!r.publishable());
        r.ua = 999;
        assert(r.publishable() && r.milliamps() == 0);
        r.status = 1; r.ua = 38000; r.uv = 8900000;
        assert(r.publishable() && r.charging() && r.milliamps() == 38 && r.millivolts() == 8900);
        r.usb = 0;
        assert(!r.publishable());
        r.status = 0;
        assert(!r.publishable());
        r.status = 2; r.percent = 0; r.ua = -38000;
        assert(r.publishable() && !r.charging());
    }
};
// Use the same sysctl-to-worker handoff as the kernel. No actual phone,
// boot parameters, or battery readings are used here.
namespace bridge {
struct IOLock { bool held=false; } guard;
IOLock *nxBatteryLock=nullptr;
static int mode=0;
extern "C" int nx_battery_request(int start) { assert(!start); return mode; }
static uint64_t nxBatteryClock() { return tick; }
static void IOLockLock(IOLock *p) { assert(!p->held); p->held=true; }
static unsigned workerDelay;
static void IOLockUnlock(IOLock *p) { assert(p->held); p->held=false; tick+=workerDelay; workerDelay=0; }
static nx_battery::Reading nxBatteryReading{};
static nx_alt::Sample nxAltReading{};
static Integration *fixture;
static unsigned trials=0, gClientCount=0;
static unsigned wakes=0;
constexpr unsigned kEvSend=16;
static void wake(unsigned ev) { assert(!guard.held && ev==kEvSend); ++wakes; }
static bool nxSmp2pPaused=false, gGlinkStarted=true;
static bool nxWatchdogOK() { assert(!guard.held); return true; }
struct Watchdog { bool allowClients() const { return true; } } nxWatchdog;
static IOLock *gClientLock=&guard;
struct Client { const char *name="IPCRTR"; QcomGlinkChannel *glink=nullptr; unsigned count=0; } gClients[2];
#define gNxBattery (fixture->live)
#define gGlink (fixture->apps)
#include "../package/NxSensorSend.inc"
#include "../package/NxUcsiBridge.inc"
#undef gGlink
#undef gNxBattery

// Use an actual IPCRTR GLINK pair for all sensor traffic. The generic
// host transport has no way to carry a sensor request in these tests.
struct SensorWire {
    unsigned lookups=0, listeners=0, pdrQueries=0, pdrAcks=0, pdrClosed=0;
    fake_ssc::Bytes sent{};
    uint8_t apBuffer[1200*8]{}, remoteBuffer[256*8]{};
    QcomGlinkChannel *remote=nullptr;
    explicit SensorWire(Integration &s) {
        auto capture=[](void *ctx,QcomGlinkChannel *,const uint8_t *p,uint32_t n) {
            assert(!guard.held && n>=32);
            auto &t=*static_cast<SensorWire *>(ctx);
            const bool close=qsh_rd32(p+4)==QCOM_QRTR_DEL_CLIENT;
            if (close) assert(n>=44 && qsh_rd32(p+32)==QCOM_QRTR_DEL_CLIENT && qsh_rd32(p+36)==1);
            const auto port=qsh_rd32(p+(close?40:12));
            const auto round=fixture->sensorRound;
            if (port==0x5301 || port==0x5302) {
                const unsigned bit=port==0x5301?1:2;
                if (close) {
                    assert((t.pdrQueries&bit) && !(t.pdrClosed&bit));
                    t.pdrClosed|=bit;
                    return;
                }
                assert(n>=32+14 && qsh_rd32(p+4)==QCOM_QRTR_DATA && qsh_rd32(p+28)==21);
                const auto *data=p+32;
                const auto bytes=qsh_rd32(p+20);
                const auto *path=bit==1?"msm/adsp/sensor_pd":"msm/adsp/audio_pd";
                const unsigned len=bit==1?18:17;
                assert(!data[0] && !data[2] && !data[4] && !data[6] && bytes+32<=n &&
                       data[5]+7u==bytes && !(t.pdrClosed&bit));
                if (data[3]==0x20) {
                    assert(!(t.pdrQueries&bit) && bytes==14+len && data[1]==1 &&
                           !memcmp(data+7,listener+7,5) && data[12]==len && !data[13] &&
                           !memcmp(data+14,path,len));
                    t.pdrQueries|=bit;
                } else {
                    assert((t.pdrQueries&bit) && !(t.pdrAcks&bit) && bytes==15+len &&
                           data[1]==2 && data[3]==0x23 && data[7]==1 && data[8]==len && !data[9] &&
                           !memcmp(data+10,path,len) && !memcmp(data+10+len,receipt+29,5));
                    t.pdrAcks|=bit;
                }
            } else if (port==0x5202+16*round || port==0x5209+16*round) {
                if (close) assert(++(port==0x5202+16*round?t.lookups:t.listeners)==1+round);
                assert(!qcom_qrtr_receive(&fixture->dsp,p,n));
            } else {
                assert(nx_qsh::Burst::client(port,round));
                t.sent.n=0; t.sent.add(p,n); ++trials;
            }
        };
        auto apReceive=[](void *ctx,QcomGlinkChannel *,const uint8_t *data,uint32_t n) {
            assert(!guard.held && ctx==&gClients[0]);
            assert(!qcom_qrtr_receive(&fixture->host,data,n));
        };
        const QcomGlinkClient peerOps={nullptr,capture}, hostOps={nullptr,apReceive};
        gClients[0]={}; gClients[1]={}; gClientCount=1; trials=0;
        gClients[0].glink=qcom_glink_channel(&s.apps,"IPCRTR",1200,8,apBuffer,&hostOps,&gClients[0],0);
        remote=qcom_glink_channel(&s.remote,"IPCRTR",256,8,remoteBuffer,&peerOps,this,1);
        s.pump();
        assert(remote && remote->up && gClients[0].glink && gClients[0].glink->up);
        s.host.send_context=&s.dsp;
        s.host.send=[](void *ctx,const uint8_t *p,uint32_t n) {
            assert(n>=32 && qsh_rd32(p+4)!=QCOM_QRTR_DEL_CLIENT);
            if (qsh_rd32(p+4)==QCOM_QRTR_DATA) assert(qsh_rd32(p+12)<0x5202);
            return qcom_qrtr_receive(static_cast<QcomQrtr *>(ctx),p,n);
        };
    }
    ~SensorWire() { gClientCount=0; }
};

static void sensors() {
    using namespace fake_ssc;
    char text[512];
    auto check=[&](const char *want) {
        assert(!nx_sensors_text(nullptr,0));
        const int n=nx_sensors_text(text,sizeof text);
        assert(n>0 && size_t(n)<sizeof text && !strcmp(text,want) && !guard.held);
    };
    mode=0;
    nxBatteryLock=nullptr;
    nxSensorsView={}; nxSensorsPending=false;
    assert(nx_trial_submit(1)==-ENOTSUP && !trials);
    check("sensors=offline sent=0 err=0 window_ms=0");
    assert(nx_sensors_submit()==-ENOTSUP);
    nxBatteryLock=&guard;
    mode=3;
    for (unsigned fault=0;fault<35;++fault) {
        Integration s(2);
        fixture=&s;
        SensorWire m(s);
        nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={}; nxSensorsView={};
        nxPanPending=nxPortPending=nxInputPending=nxSensorsPending=false;
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            assert(!guard.held);
            s.pump(); // deliver queued GLINK requests to the synthetic PMIC
        };
        auto send=[&](const Bytes &p,unsigned port=42) {
            assert(!qcom_qrtr_send_data(&s.dsp,port,1,0x5202,p.data,p.n));
        };
        struct Ssc { unsigned count=0,registryCalls=0; Bytes last{}; } peer;
        auto receive=[](void *ctx,QcomQrtr *,uint32_t local,uint32_t from,uint32_t port,
                        const uint8_t *p,uint32_t n) {
            auto &s=*static_cast<Ssc *>(ctx);
            assert(!guard.held && from==1 && local==42 && port==0x5202);
            s.last.n=0;
            s.last.add(p,n);
            if (n>=7 && qsh_rd16(p+1)==256) ++s.registryCalls;
            else ++s.count;
        };
        s.notify(initialUp);
        s.complete();
        pump();
        assert(nx_sensors_submit()==-EAGAIN);
        s.host.remote_node=2; // the paired in-memory router starts after HELLO
        assert(!qcom_qrtr_add_service(&s.dsp,400,1,42,receive,&peer));
        pump();
        check("sensors=idle sent=0 err=0 window_ms=5000");
        assert(nx_trial_submit(1)==-EAGAIN && nx_trial_submit(7)==-EINVAL && !trials);
        if (fault==1) {
            tick=5000;
            assert(nx_sensors_submit()==-EAGAIN);
            pump();
            assert(!peer.count && !nx_ucsi_connection(nullptr,nullptr));
            continue;
        }
        if (fault==2) {
            assert(!nx_usb_input_submit() && nx_sensors_submit()==-EBUSY);
            pump();
            assert(nx_sensors_submit()==-EBUSY && s.inputs==1 && !peer.count);
            continue;
        }
        if (fault==3) {
            assert(!nx_pan_submit() && nx_sensors_submit()==-EBUSY);
            pump();
            assert(nx_sensors_submit()==-EBUSY && s.enables==1 && !peer.count);
            continue;
        }
        if (fault==4) {
            assert(!nx_ucsi_submit() && nx_sensors_submit()==-EBUSY);
            pump();
            assert(nx_sensors_submit()==-EBUSY && s.connectorPackets==1 && !peer.count);
            continue;
        }
        if (fault==5) tick=4999;
        const auto baseline=wakes;
        assert(!s.sensorsOpened && !nx_sensors_submit() && !peer.count && nx_sensors_submit()==-EBUSY);
        assert(wakes==baseline+1 && s.live.pollMs()==250);
        check("sensors=pending sent=0 err=0 window_ms=0");
        assert(nx_ucsi_submit()==-EBUSY && nx_pan_submit()==-EBUSY && nx_usb_input_submit()==-EBUSY);
        if (fault==6) {
            tick=1000;
            pump();
            assert(!peer.count && !nxSensorsPending && !nx_sensors_submit());
        }
        if (fault==5) tick+=999;
        if (fault==19) {
            assert(!qcom_qrtr_add_service(&s.host,123,1,0x5209,receive,&peer));
            pump();
            check("sensors=failed sent=0 err=8 window_ms=0");
            assert(!s.sensorsOpened && !peer.count && !m.lookups && !m.listeners && s.live.timed());
            continue;
        }
        if (fault>=24 && fault<=26) {
            gClients[0].count=1;
            for (unsigned i=0;i<95;++i) {
                pump(); tick+=s.live.pollMs();
                assert(!s.sensorsOpened && !peer.count && s.live.pollMs()==20);
            }
            assert(tick==1900);
            if (fault==25) tick=2000;
            if (fault==26) s.notifySensor(initialUp); // reply before a REGISTER was sent
            gClients[0].count=0;
            if (fault!=24) {
                pump(); pump();
                check("sensors=failed sent=0 err=8 window_ms=0");
                assert(!m.listeners && !m.lookups && !s.sensorsOpened && !peer.count && s.live.pollMs()==250);
                continue;
            }
        }
        pump();
        assert(s.sensorsOpened==1 && !s.sensorsAck && !peer.count && s.messages==1 && s.live.pollMs()==20);
        check("sensors=domain sent=0 err=0 window_ms=0");
        assert(nx_sensors_submit()==-EBUSY && nx_ucsi_submit()==-EBUSY);
        s.notifySensor(initialUp,17); // other notifier cannot qualify the sensor
        pump();
        assert(!peer.count && s.gets==6);
        if ((fault>=10 && fault<=14) || fault==20 || fault==21 || fault==22) {
            if (fault==10) tick+=2000;
            if (fault==11) s.notifySensor(upEvent); // charger_pd path on sensor port
            if (fault==12) s.notifySensor(ackOk); // wrong transaction
            if (fault==13) { s.notifySensor(noState); tick+=2000; }
            if (fault==14) { s.notifySensor(initialUp); s.domainEvent(0x2f); }
            if (fault==20) { s.notifySensor(noState); s.notifySensor(sensorEvent); s.notifySensor(ackOk); }
            if (fault==21 || fault==22) {
                s.notifySensor(noState); s.notifySensor(sensorEvent); pump();
                assert(s.sensorsAck==1 && !peer.count);
                if (fault==21) {
                    uint8_t rejected[sizeof ackOk];
                    memcpy(rejected,ackOk,sizeof rejected);
                    rejected[10]=1;
                    s.notifySensor(rejected);
                } else tick+=2000;
            }
            pump();
            check("sensors=failed sent=0 err=8 window_ms=0");
            assert(!peer.count && s.gets==6 && s.messages==1 && s.live.timed());
            assert(s.sensorsAck==unsigned(fault==14 || fault==21 || fault==22) &&
                   nx_sensors_submit()==-EIO && !nx_usb_input_submit());
            assert(m.listeners==1 && !m.lookups);
            continue;
        }
        if (fault==29 || fault==30) {
            s.notifySensor(noState); s.notifySensor(sensorEvent);
            gClients[0].count=1;
            pump();
            assert(!s.sensorsAck && !peer.count && s.live.pollMs()==20);
            tick+=900;
            if (fault==30) s.notifySensor(ackOk);
            gClients[0].count=0;
            pump();
            if (fault==30) {
                check("sensors=failed sent=0 err=8 window_ms=0");
                assert(!s.sensorsAck && !peer.count && m.listeners==1 && s.live.pollMs()==250);
                continue;
            }
            assert(s.sensorsAck==1 && !peer.count);
            s.notifySensor(ackOk);
        } else if (fault==15 || fault==23) {
            s.notifySensor(sensorEvent);
            if (fault==23) s.notifySensor(sensorEvent);
            s.notifySensor(noState);
            assert(!s.sensorsAck); // no recursive send from the receive callback
            pump();
            assert(s.sensorsAck==1 && !peer.count);
            s.notifySensor(ackOk);
            if (fault==23) s.notifySensor(sensorEvent);
        } else s.notifySensor(initialUp);
        if (fault==27 || fault==28) {
            gClients[0].count=1;
            pump();
            assert(!peer.count && !nxSensorsView.sent && s.live.pollMs()==20);
            tick+=1100;
            send(ack(1)); // cannot satisfy a not-yet-sent lookup
            pump();
            assert(!peer.count && !nxSensorsView.sent && s.live.pollMs()==20);
            gClients[0].count=0;
            if (fault==28) {
                tick=4000;
                pump(); pump();
                check("sensors=failed sent=0 err=3 window_ms=0");
                assert(!peer.count && m.listeners==1 && !m.lookups && s.live.pollMs()==250);
                continue;
            }
        }
        pump();
        assert(nx_ucsi_submit()==-EBUSY && nx_pan_submit()==-EBUSY && nx_usb_input_submit()==-EBUSY);
        check("sensors=registry sent=0 err=0 window_ms=0");
        const auto reg=request(256,6);
        assert(!peer.count && peer.registryCalls==1 && peer.last.n==reg.n &&
               !memcmp(peer.last.data,reg.data,reg.n));
        if (fault==34) {
            tick+=1000; pump();
            check("sensors=failed sent=0 err=3 window_ms=0");
            assert(m.listeners==1 && m.lookups==1 && !peer.count && nx_sensors_submit()==-EIO);
            continue;
        }
        send(ack(256)); pump();
        assert(!peer.count && peer.registryCalls==1 && nx_trial_submit(1)==-EBUSY);
        if (fault>=32) {
            if (fault==33) gClientCount=0;
            send(report(fake_ssc::lookup,768,registry(0))); pump();
            gClientCount=1;
            check("sensors=missing sent=0 err=0 window_ms=0");
            assert(nx_sensors_submit()==-EAGAIN && nx_trial_submit(1)==-EAGAIN);
            tick+=1000; pump();
            assert(nxSensorsView.canRenew(tick)==(fault==32) && !peer.count && s.live.timed());
            if (fault==32) {
                s.sensorRound=1;
                assert(!nx_sensors_submit()); pump();
                assert(nxSensorsView.round==1 && s.sensorsOpened==2 && !peer.count);
            }
            continue;
        }
        send(report(fake_ssc::lookup,768,registry())); pump();
        check("sensors=running sent=1 err=0 window_ms=0");
        assert(peer.count==1 && s.gets==6 && s.messages==1);
        assert(!m.lookups && !m.listeners && (fault!=23 || s.sensorsAck==1));
        if (fault==16 || fault==17) {
            s.domainEvent(0x0f);
            if (fault==17) s.domainEvent(0x1f,0x1235);
            pump();
            check("sensors=failed sent=1 err=8 window_ms=0");
            assert(nx_sensors_submit()==-EIO && s.gets==6 && s.live.timed() && peer.count==1);
            assert(m.listeners==1 && m.lookups==1);
            continue;
        }
        if (fault==7) {
            nxBatteryInterrupted();
            check("sensors=failed sent=1 err=2 window_ms=0");
            assert(nx_sensors_submit()==-EIO);
            continue;
        }
        if (fault==8 || fault==9) {
            if (fault==8) tick=1000;
            else s.host.service_hook(s.host.service_hook_context,&s.host,400,1,2,42,0);
            pump();
            assert(nx_sensors_submit()==-EIO && !nx_usb_input_submit());
            pump();
            assert(s.inputs==1 && s.gets==6 && s.live.timed() && peer.count==1);
            continue;
        }
        for (unsigned k=0;k<6;++k) {
            const auto expected=request(k+1,k);
            assert(peer.count==k+1 && peer.last.n==expected.n && !memcmp(peer.last.data,expected.data,expected.n));
            tick+=100;
            send(ack(k+1),21); // wrong remote endpoint
            send(report(fake_ssc::lookup,768,names(k)));
            pump();
            assert(peer.count==k+1);
            tick+=100;
            send(ack(k+1));
            if (fault==31 && k==0) {
                gClients[0].count=1;
                pump();
                tick+=1100;
                send(ack(1));
                pump();
                assert(peer.count==1 && nxSensorsView.sent==1 && s.live.pollMs()==20);
                gClients[0].count=0;
            }
            pump();
        }
        check("sensors=ready sent=6 err=0 window_ms=0 done=3f present=00 available=00 physical=00"
              " primary=00 stream=00 change=00 hlos_bad=00 dri_known=00 dri=00"
              " eligible=00 models=unknown,unknown,unknown,unknown,unknown,unknown age_ms=0 round=1");
        assert(nx_sensors_submit()==-EALREADY && s.messages==1 && peer.count==6 && s.gets==6);
        assert(!m.listeners && m.lookups==1 && s.live.pollMs()==250);
        if (fault==18) {
            s.domainEvent(0x0f);
            pump();
            check("sensors=failed sent=6 err=8 window_ms=0");
            assert(s.sensorsAck==1 && nx_trial_submit(1)==-EAGAIN && s.live.timed());
            assert(m.listeners==1 && m.lookups==1);
            continue;
        }
        auto when=tick;
        tick=Sample::refreshMs;
        pump();
        assert(s.gets==7 && nxSensorsView.live(tick) && peer.count==6 && !s.inputs && !s.enables);
        tick=when+NxSensors::ageMs;
        check("sensors=expired sent=6 err=0 window_ms=0");
        nxBatteryInterrupted();
        check("sensors=failed sent=6 err=2 window_ms=0");
    }
    nxBatteryLock=nullptr; nxSensorsView={}; nxSensorsPending=false; mode=0;
}

static void sensorTrials() {
    using namespace fake_ssc;
    nxBatteryLock=&guard;
    mode=3;
    for (unsigned fault=0;fault<16;++fault) {
        Integration s(2);
        fixture=&s;
        nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
        nxSensorsView={}; nxTrialView={}; nxTrialPending=0;
        nxPanPending=nxPortPending=nxInputPending=nxSensorsPending=false;
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            s.pump();
        };
        SensorWire wire(s);
        auto &sent=wire.sent;
        auto *remote=wire.remote;
        s.notify(initialUp);
        s.complete();
        assert(remote && remote->up && gClients[0].glink && gClients[0].glink->up);
        s.host.remote_node=2;
        auto discovery=[](void *,QcomQrtr *,uint32_t p,uint32_t node,uint32_t src,const uint8_t *,uint32_t) {
            assert(!guard.held && p==42 && node==1 && src==0x5202);
        };
        assert(!qcom_qrtr_add_service(&s.dsp,400,1,42,discovery,nullptr));
        pump();
        uint8_t panReply[12]={0x0c,0x80,0,0,1,0,0,0,0x15};
        if (fault>=13) {
            assert(!nx_pan_submit()); pump();
            assert(!qcom_glink_send(&s.remote,s.pmic,panReply,sizeof panReply)); pump();
            assert(s.enables==1 && nxPanView.state==NxPan::Listening);
        }
        assert(!nx_sensors_submit()); pump();
        assert(s.sensorsOpened==1);
        s.notifySensor(initialUp); pump();
        auto send=[&](const Bytes &payload,uint32_t dest=0x5202) {
            uint8_t packet[1200];
            auto n=qcom_qrtr_pack_client(&s.dsp,packet,sizeof packet,43,dest,payload.data,payload.n);
            assert(n>32 && n<=sizeof packet);
            packet[12]=42; // from the DSP's registered service, not a dynamic client
            assert(!qcom_glink_send(&s.remote,remote,packet,n)); pump();
        };
        send(ack(256)); send(report(fake_ssc::lookup,768,registry()));
        for (unsigned k=0;k<6;++k) {
            send(ack(2*k+1)); send(report(fake_ssc::lookup,768,names(k,100+k)));
            send(ack(2*k+2));
            Bytes pb{};
            pb.blob(1,suid(100+k));
            pb.blob(2,event(128,props(k,k<2)));
            // Fill a legal maximum report with an opaque protobuf extension.
            // The combined QRTR and QMI frame is larger than a 1 KiB FIFO.
            assert(pb.n<800);
            Bytes extra{};
            extra.n=1000-pb.n-3;
            pb.blob(7,extra);
            assert(pb.n==1000 && ind(pb).n==1023);
            send(ind(pb));
        }
        assert(nxSensorsView.phase==NxSensors::Complete && nxSensorsView.eligible==63 && !trials &&
               wire.lookups==1 && s.live.pollMs()==250);
        char text[512]{};
        auto check=[&](const char *want) {
            assert(nx_trial_text(text,sizeof text)>0 && strstr(text,want) && !guard.held);
        };
        check("sample=idle kind=0 tried=00 options=3f window_ms=5000");
        assert(!nx_trial_submit(1) && nx_trial_submit(2)==-EBUSY && nx_ucsi_submit()==-EBUSY);
        check("sample=pending kind=1");
        if (fault==1) {
            tick=1000;
            pump();
            assert(!trials && !nxTrialPending && !nx_trial_submit(1));
        }
        if (fault==2) gClients[0].count=1;
        if (fault==3) { gClients[1]=gClients[0]; ++gClientCount; }
        if (fault==4) nxSmp2pPaused=true;
        pump();
        if (fault>=2 && fault<=4) {
            check("sample=failed kind=1");
            nxSmp2pPaused=false; gClients[0].count=0;
            assert(!trials && !nxTrialView.uncertain && nx_trial_submit(1)==-EALREADY);
            continue;
        }
        assert(trials==1 && sent.n>32 && !nxTrialPending && s.live.pollMs()==20);
        auto checkWire=[&](bool disable) {
            const auto q=trialRequest(0,100,disable);
            assert(qsh_rd32(sent.data+12)==0x5203 && qsh_rd32(sent.data+28)==42 &&
                   qsh_rd32(sent.data+20)==q.n && !memcmp(sent.data+32,q.data,q.n));
        };
        checkWire(false);
        assert(nx_usb_input_submit()==-EBUSY && nx_pan_submit()==-EBUSY && nx_trial_submit(1)==-EBUSY);
        check("sample=arming kind=1");
        if (fault>=13) {
            // PAN has priority while an ENABLE response is still in
            // flight. Keep waiting for that specific reply, do not
            // abandon an active stream or publish its first sample.
            uint8_t dp[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff,0,1,3};
            dp[20]=0xc4;
            assert(!qcom_glink_send(&s.remote,s.pmic,dp,sizeof dp)); pump();
            assert(nxPanView.waiting && s.acks==1 && s.gets==6 && trials==1);
            assert(nxTrialView.phase==NxTrial::Arming && nxTrialView.error==NxTrial::Busy);
            if (fault==13) {
                assert(!qcom_glink_send(&s.remote,s.pmic,panReply,sizeof panReply)); pump();
            }
            send(report(100,1025,reading(0)),0x5203);
            assert(!nxTrialView.count && trials==1);
            tick+=fault==15?1000:999;
            send(ack(1),0x5203);
            if (fault==15) {
                assert(trials==2 && nxTrialView.uncertain && !nxTrialView.stopped);
                assert(nx_trial_submit(2)==-EBUSY && !nxTrialPending); // PAN reply is still due
            } else {
                assert(trials==2 && nxTrialView.phase==NxTrial::Stopping);
                checkWire(true);
                send(ack(2),0x5203);
                assert(trials==3 && nxTrialView.stopped && !nxTrialView.uncertain);
            }
            assert(qsh_rd32(sent.data+4)==6 && nxTrialView.closed && s.acks==1);
            check("sample=failed kind=1");
            assert(!strstr(text,"data=") && nxTrialView.error==NxTrial::Busy);
            if (fault!=13) {
                assert(!qcom_glink_send(&s.remote,s.pmic,panReply,sizeof panReply)); pump();
            }
            assert(nxPanView.notices==1 && nxPanView.confirmed==1 && !nxPanView.waiting);
            if (fault==15) assert(nx_trial_submit(2)==-EIO && !nxTrialPending);
            tick=Sample::refreshMs; pump(); s.complete(); pump();
            assert(s.gets==12 && s.enables==1 && s.acks==1 && !guard.held);
            continue;
        }
        if (fault==10 || fault==11) {
            // Even an identical NEW_SERVER after DEL_SERVER within
            // one worker tick must revoke the old client's identity.
            auto announce=[&](unsigned command,unsigned service) {
                Bytes frame{};
                const unsigned words[]={1,command,2,0xfffffffe,0,20,1,0xfffffffe,command,service,1,2,42};
                for (unsigned value : words) frame.fixed(value,4);
                assert(!qcom_glink_send(&s.remote,remote,frame.data,frame.n));
            };
            announce(fault==10?5:4,fault==10?400:64);
            announce(4,400);
            pump();
            check("sample=failed kind=1");
            assert(!strstr(text,"data=") && nxTrialView.uncertain && nx_trial_submit(2)==-EIO);
            assert(trials==1 && s.gets==6 && s.live.timed());
            continue;
        }
        if (fault==12) {
            // No client TLV on the report even though the reply named it.
            send(ack(1),0x5203);
            send(report(100,1025,reading(0),0),0x5203);
            checkWire(true);
            send(ack(2),0x5203);
            check("sample=failed kind=1");
            assert(!strstr(text,"data=") && nxTrialView.stopped && nxTrialView.closed &&
                   !nxTrialView.uncertain && trials==3 && s.gets==6);
            continue;
        }
        if (fault==8) {
            s.domainEvent(0x0f); pump();
            check("sample=failed kind=1");
            assert(!strstr(text,"data=") && nxTrialView.uncertain && nx_trial_submit(2)==-EIO);
            assert(trials==1 && s.sensorsAck==1 && s.gets==6);
            continue;
        }
        if (fault==7) {
            IOLockLock(nxBatteryLock);
            nxTrialWithdraw();
            nxTrialWithdraw();
            IOLockUnlock(nxBatteryLock);
            check("sample=failed");
            assert(nxTrialView.uncertain && !nxTrialView.count && nx_trial_submit(2)==-EIO);
            continue;
        }
        send(report(100,1025,reading(0)),0x5203);
        assert(!nxTrialView.count && trials==1);
        send(ack(1),0x5203);
        assert(trials==2 && !nxTrialView.count);
        checkWire(true);
        check("sample=stopping");
        if (fault==5) {
            tick+=1000;
            pump();
            check("sample=failed");
            assert(nxTrialView.uncertain && !nxTrialView.count && nx_trial_submit(2)==-EIO);
            continue;
        }
        send(ack(2),0x5203);
        assert(trials==3 && qsh_rd32(sent.data+4)==6 && qsh_rd32(sent.data+40)==0x5203 &&
               s.live.pollMs()==250);
        check("sample=ready kind=1 tried=01 options=3e");
        check("stopped=1 closed=1 uncertain=0 count=1 accuracy=3 data=150250,0,0 axis=na age_ms=0");
        if (fault==9) {
            s.domainEvent(0x0f); pump();
            check("sample=failed kind=1");
            assert(!strstr(text,"data=") && !nxTrialView.uncertain && nx_trial_submit(2)==-EAGAIN);
            assert(trials==3 && s.sensorsAck==1 && s.gets==6);
            continue;
        }
        assert(nx_trial_submit(1)==-EALREADY && nx_trial_submit(512+2)==-EAGAIN &&
               nx_trial_submit(1024+8+2)==-EAGAIN && !nx_trial_submit(512+8+2));
        check("sample=pending kind=2");
        assert(!strstr(text,"data="));
        if (fault==6) nxBatteryInterrupted();
        else { tick+=1000; pump(); }
        assert(nx_trial_text(text,sizeof text)>0 && !strstr(text,"data=") && !nxTrialPending);
        assert(s.gets==6 && s.messages==1 && !s.inputs && !s.enables && trials==3);
    }
    nxBatteryLock=nullptr; mode=0; gClientCount=0;
}

// Use a new notifier, metadata and data port each round. Include actual
// PMIC refreshes and inject old PD / metadata / sample traffic after renewal.
static void sensorRenewal() {
    using namespace fake_ssc;
    nxBatteryLock=&guard; mode=3;
    for (unsigned fault=0;fault<9;++fault) {
        Integration s(2);
        fixture=&s;
        nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
        nxSensorsView={}; nxTrialView={}; nxTrialPending=0;
        nxPanPending=nxPortPending=nxInputPending=nxSensorsPending=false;
        SensorWire wire(s);
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            s.pump();
        };
        char text[512]{};
        auto meta=[&](const char *prefix) {
            assert(nx_sensors_text(text,sizeof text)>0);
            if (strstr(text,prefix)!=text)
                fprintf(stderr,"fault=%u round=%u expected %s, got %s\n",fault,s.sensorRound,prefix,text);
            assert(strstr(text,prefix)==text);
        };
        s.notify(initialUp); s.complete();
        s.host.remote_node=2;
        struct Service { unsigned count=0; } peer;
        auto discovery=[](void *ctx,QcomQrtr *,uint32_t p,uint32_t node,uint32_t src,
                          const uint8_t *data,uint32_t n) {
            auto &peer=*static_cast<Service *>(ctx);
            assert(!guard.held && p==42 && node==1 && src==0x5202+16*fixture->sensorRound);
            assert(n>=7);
            if (qsh_rd16(data+1)==256) { assert(peer.count==fixture->sensorRound*7); return; }
            assert(qsh_rd16(data+1)==1+peer.count%7);
            ++peer.count;
        };
        assert(!qcom_qrtr_add_service(&s.dsp,400,1,42,discovery,&peer));
        pump();
        auto send=[&](const Bytes &b,unsigned dest) {
            assert(!qcom_qrtr_send_data(&s.dsp,42,1,dest,b.data,b.n)); pump();
        };
        for (unsigned round=0;round<16;++round) {
            s.sensorRound=round;
            const auto base=0x5202+16*round;
            assert(!nx_sensors_submit() && nx_sensors_submit()==-EBUSY);
            meta("sensors=pending sent=0 err=0 window_ms=0");
            pump();
            if (round && fault==1) {
                assert(s.sensorsOpened==1 && nxSensorsView.phase==NxSensors::Stopped);
                assert(nx_sensors_submit()==-EIO); break;
            }
            assert(s.sensorsOpened==round+1 && nxSensorsView.round==round);
            meta("sensors=domain");
            if (round) {
                // A late UP from the old notifier must not bypass registration.
                assert(!qcom_qrtr_send_data(&s.dsp,21,1,base-16+7,initialUp,sizeof initialUp));
                pump();
                meta("sensors=domain");
                assert(peer.count==round*7);
            }
            s.notifySensor(initialUp); pump();
            assert(peer.count==round*7 && nxSensorsView.registryAsked && !nxSensorsView.sent);
            if (round) {
                send(ack(256),base-16);
                send(report(fake_ssc::lookup,768,registry()),base-16);
                assert(peer.count==round*7 && !nxSensorsView.sent);
            }
            send(report(fake_ssc::lookup,768,registry()),base);
            send(ack(256),base);
            assert(peer.count==round*7+1);
            if (round) {
                send(ack(1),base-16);
                send(report(fake_ssc::lookup,768,names(0,999)),base-16);
                assert(peer.count==round*7+1 && nxSensorsView.sent==1);
            }
            send(ack(1),base); send(report(fake_ssc::lookup,768,names(0,100+round)),base);
            send(ack(2),base); send(report(100+round,128,props(0,true)),base);
            for (unsigned k=1;k<6;++k) {
                send(ack(2+k),base);
                if (k==5 && fault==2) gClients[0].count=1;
                send(report(fake_ssc::lookup,768,names(k,0)),base);
                gClients[0].count=0;
            }
            assert(nxSensorsView.live(tick) && nxSensorsView.eligible==1 && nxSensorsView.sent==7);
            assert(nx_trial_text(text,sizeof text)>0 && strstr(text,"sample=idle kind=0 tried=00 options=01"));
            char stamp[32];
            snprintf(stamp,sizeof stamp," round=%u ",round+1);
            assert(strstr(text,stamp) && nx_sensors_text(text,sizeof text)>0);
            stamp[strlen(stamp)-1]=0;
            assert(strstr(text,stamp));
            const auto self=(round+1)*512+1;
            const auto other=(round?round:2)*512+1;
            assert(nx_trial_submit(other)==-EAGAIN && nx_trial_submit(self+16)==-EAGAIN);
            assert(nx_trial_submit(self+8)==-EINVAL && !nxTrialPending);
            assert(!nx_trial_submit(self)); pump();
            assert(nxTrialView.phase==NxTrial::Arming && qsh_rd32(wire.sent.data+12)==base+1);
            if (round) {
                send(ack(1),base-15);
                send(report(99+round,1025,reading(0)),base-15);
                assert(nxTrialView.phase==NxTrial::Arming && !nxTrialView.count);
            }
            send(ack(1),base+1);
            send(report(100+round,1025,reading(0)),base+1);
            assert(nxTrialView.phase==NxTrial::Stopping);
            if (fault==3) { tick+=1000; pump(); }
            else {
                if (fault==4) gClientCount=0;
                send(ack(2),base+1);
                gClientCount=1;
            }
            if (fault==3) {
                assert(nxTrialView.uncertain && nx_sensors_submit()==-EIO);
            } else if (fault==4) {
                assert(!nxTrialView.fresh(tick) && nxTrialView.stopped && !nxTrialView.closed &&
                       !nxTrialView.uncertain && nxTrialView.error==NxTrial::ReleaseFailed);
                assert(nx_trial_text(text,sizeof text)>0 && !strstr(text,"data=") &&
                       strstr(text,"sample=failed kind=1 tried=01 options=00 window_ms=0") &&
                       strstr(text,"err=9 stopped=1 closed=0 uncertain=0"));
                assert(nx_trial_submit(2)==-EAGAIN && nx_sensors_submit()==-EALREADY);
            } else {
                assert(nxTrialView.fresh(tick) && nxTrialView.stopped && nxTrialView.closed);
                assert(nx_trial_submit(1)==-EALREADY && nx_sensors_submit()==-EALREADY);
            }
            const auto when=nxSensorsView.sampled;
            for (unsigned i=1;i<=3;++i) {
                tick=when+i*10000;
                if (i==3 && fault==5) gClients[0].count=1;
                if (i==3 && fault==6) s.domainEvent(0x1f);
                pump();
                assert(s.gets==6+round*18+(i-1)*6+1 && nxSensorsView.round==round);
                if (i==3) assert(!nxSensorsView.live(tick));
                gClients[0].count=0;
                s.complete(); pump();
            }
            assert(!nxSensorsView.live(tick) && s.sensorsOpened==round+1);
            assert(nx_trial_text(text,sizeof text)>0 && !strstr(text,"data="));
            if ((fault>=2 && fault<=6) || round==15) {
                assert(!nxSensorsView.canRenew(tick));
                meta("sensors=expired sent=7 err=0 window_ms=0");
                assert(nx_sensors_submit()==(fault==3?-EIO:-EALREADY));
                break;
            }
            meta("sensors=renew sent=7 err=0 window_ms=5000");
            assert(nxSensorsView.canRenew(tick));
            for (unsigned i=0;i<8;++i) pump();
            assert(s.sensorsOpened==round+1 && peer.count==(round+1)*7);
            if (fault==1) assert(!qcom_qrtr_add_service(&s.host,123,1,base+16+6,discovery,&peer));
            if (fault==7) {
                // A backwards clock also stops the parent PMIC session.
                --tick; pump(); meta("sensors=offline sent=0 err=0 window_ms=0");
                assert(!s.live.timed() && nx_sensors_submit()==-EAGAIN); break;
            }
            if (fault==8) {
                assert(!nx_sensors_submit()); tick+=1000; pump();
                meta("sensors=renew sent=7 err=0 window_ms=4000");
                assert(s.sensorsOpened==round+1); break;
            }
        }
    }
    nxBatteryLock=nullptr; nxSensorsView={}; nxTrialView={}; mode=0; gClientCount=0;
}

static void powerSensors() {
    char text[192];
    auto check=[&](const char *value) {
        const int n=nx_power_sensor_text(text,sizeof text);
        assert(n>0 && n==int(strlen(text)) && !strncmp(text,value,strlen(value)) && !guard.held);
    };
    assert(!nx_power_sensor_text(nullptr,1) && !nx_power_sensor_text(text,0));
    check("power=offline gen=0 field=0 blocked=00 err=0 window_ms=0");
    assert(nx_power_sensor_submit(1)==-ENOTSUP);
    mode=3;
    nxBatteryLock=&guard;
    using M=nx_battery::PowerSensors;
    static_assert(M::budgetMs==4000 && M::bit(1)==1 && M::bit(8)==128 && !M::bit(9));
    // Backpressure consumes no request. A send error retires only this ID.
    M blocked;
    assert(!blocked.start(9,0) && blocked.start(3,0));
    blocked.tick(1,[](const uint8_t *,unsigned n){assert(n==24);return -1;});
    assert(blocked.running());
    blocked.tick(2,[](const uint8_t *,unsigned){return -2;});
    assert(blocked.view.error==M::Send && blocked.view.blocked==4 && !blocked.start(3,3));
    assert(blocked.start(4,4));
    blocked.tick(3,[](const uint8_t *,unsigned){assert(false);return 0;});
    assert(blocked.view.error==M::Timeout && blocked.view.blocked==12);
    // A stale reply to a never-issued GET must not manufacture a failed
    // generation. The field is still retired for the life of the PD.
    M late;
    late.queuedExpired(1);
    const uint8_t unexpected[24]={10,128,0,0,1,0,0,0,0x32,0,0,0,10,0,0,0,20};
    assert(late.receive(unexpected,sizeof unexpected,0));
    assert(late.view.phase==M::View::Expired && !late.view.generation && late.view.blocked==1);
    assert(!late.start(1,1) && late.start(2,1));
    M end;
    end.view.generation=UINT32_MAX-1;
    assert(end.start(7,0));
    end.invalidate();
    assert(!end.start(8,1) && end.view.generation==UINT32_MAX);
    constexpr unsigned ids[]={10,15,32,33,34,35,15,11};
    constexpr int raw[]={-155,308,352,391,403,-7,1,128};
    for (unsigned fault=0;fault<=13;++fault) {
        Integration s(2);
        fixture=&s;
        nxPowerView={}; nxPowerPending=0;
        nxInputView={}; nxInputPending=false;
        nxPortView={}; nxPortPending=false;
        nxPanView={}; nxPanPending=false;
        nxBatteryReading={};
        auto pump=[&]() { nxPortService(); s.pump(); };
        s.notify(initialUp); pump();
        assert(nx_power_sensor_submit(0)==-EINVAL && nx_power_sensor_submit(9)==-EINVAL);
        assert(nx_power_sensor_submit(1)==-EAGAIN);
        s.complete(); nxBatteryReading=Reading::capture(s.live.report); pump();
        assert(!s.powerReads && s.gets==6);
        check("power=idle gen=0 field=0 blocked=00 err=0 window_ms=5000");
        if (!fault) {
            for (unsigned f=1;f<=8;++f) {
                assert(!nx_power_sensor_submit(f));
                check("power=pending");
                assert(!strstr(text,"raw="));
                assert(nx_ucsi_submit()==-EBUSY && nx_usb_input_submit()==-EBUSY &&
                       nx_power_sensor_submit(f)==-EBUSY && nx_sensors_submit()==-EBUSY &&
                       nx_pan_submit()==-EBUSY && nx_trial_submit(1)==-EBUSY);
                pump(); pump();
                check("power=running");
                const bool usb=f==1 || f>6;
                assert(s.live.pollMs()==20 && nxPowerView.generation==f && s.powerReads==f && s.gets==6);
                assert(s.powerOp==(usb?50u:48u) && s.powerId==ids[f-1]);
                assert(nx_usb_input_submit()==-EBUSY && nx_power_sensor_submit(f)==-EBUSY);
                tick+=10;
                s.property(uint8_t(ids[f-1]),raw[f-1],usb);
                pump();
                char expected[160];
                snprintf(expected,sizeof expected,"power=ready gen=%u field=%u blocked=00 raw=%d age_ms=0 window_ms=%u",
                         f,f,raw[f-1],5000-10*f);
                check(expected);
                assert(s.live.pollMs()==250 && !s.inputs && !s.connectorPackets && !s.enables);
            }
            tick+=4000;
            check("power=expired gen=8 field=8");
            assert(!strstr(text,"raw="));
            tick=5000;
            assert(nx_power_sensor_submit(4)==-EAGAIN);
            tick=10000;
            s.pump(); pump();
            assert(s.gets==7 && s.powerReads==8);
            continue;
        }
        assert(!nx_power_sensor_submit(1));
        if (fault==1) {
            tick=1000; pump();
            check("power=expired gen=0 field=1");
            assert(!s.powerReads && !nx_power_sensor_submit(1));
        }
        if (fault==2) {
            nxBatteryInterrupted();
            check("power=offline");
            assert(!nxPowerPending && !s.powerReads && nx_power_sensor_submit(1)==-EAGAIN);
            continue;
        }
        pump();
        assert(s.powerReads==1);
        if (fault==3) {
            nxBatteryInterrupted();
            check("power=failed gen=1 field=1 blocked=01 err=1");
            s.property(10,995,true);
            assert(!s.live.powerView().fresh(tick));
            continue;
        }
        if (fault==4) {
            tick=4000;
            pump();
            check("power=failed gen=1 field=1 blocked=01 err=2");
            s.property(10,995,true); pump();
        } else if (fault==5 || fault==6) {
            s.property(10,fault==5?INT32_MIN:INT32_MAX,true); pump();
        } else if (fault==7 || fault==8) {
            uint8_t reply[24]={10,128,0,0,1,0,0,0,0x32,0,0,0,10,0,0,0,1,0,0,0,5};
            assert(!qcom_glink_send(&s.remote,s.pmic,reply,fault==7?24:20));
            s.pump(); pump();
            if (fault==7) check("power=failed gen=1 field=1 blocked=01 err=5");
        } else if (fault==9 || fault==10) {
            const uint8_t notice[16]={10,128,0,0,2,0,0,0,7,0,0,0,0x32};
            if (fault==10) s.property(10,2100,true);
            assert(!qcom_glink_send(&s.remote,s.pmic,notice,sizeof notice));
            s.pump(); pump();
            if (fault==9) {
                assert(nx_power_sensor_submit(2)==-EBUSY);
                s.property(10,2100,true); pump();
            }
            check("power=expired gen=1 field=1");
            assert(!strstr(text,"raw=") && !nx_power_sensor_submit(1));
            continue;
        } else if (fault==11) {
            s.property(15,1,false); // wrong property, cannot complete USB TEMP
            pump(); check("power=running gen=1 field=1 blocked=02");
            s.property(10,-5,true);
            pump(); check("power=ready gen=1 field=1 blocked=02 raw=-5");
            assert(nx_power_sensor_submit(2)==-EIO && !nx_power_sensor_submit(7));
            continue;
        } else if (fault==12) {
            s.property(10,2334,true); pump();
            s.property(10,2334,true); pump(); // duplicate
        } else if (fault==13) {
            s.apps.broken=1; s.live.poll(s.apps,false);
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            assert(!nxPowerView.fresh(tick) && s.powerReads==1);
            continue;
        } else {
            s.property(10,1000,true); pump();
            check("power=ready gen=1 field=1 blocked=00 raw=1000");
            continue;
        }
        check("power=failed gen=1 field=1 blocked=01");
        assert(!strstr(text,"raw=") && nx_power_sensor_submit(1)==-EIO && !nx_power_sensor_submit(2));
        pump();
        assert(s.powerReads==2 && s.powerOp==48 && s.powerId==15);
        s.property(15,200); pump();
        check("power=ready gen=2 field=2 blocked=01 raw=200");
        tick=10000; s.pump(); pump();
        assert(s.gets==7 && s.powerReads==2);
        s.complete(); pump();
        assert(s.gets==12 && s.live.report.capacity==51 && s.powerReads==2);
    }
    nxPowerView={}; nxPowerPending=0;
    nxInputView={}; nxPortView={}; nxBatteryReading={};
    mode=0; nxBatteryLock=nullptr;
}

static void inputs() {
    char buf[160];
    auto check = [&](const char *prefix) {
        const int n = nx_usb_input_text(buf, sizeof buf);
        assert(n > 0 && size_t(n) < sizeof buf && !strncmp(buf, prefix, strlen(prefix)) && !guard.held);
    };
    check("usb_input=offline gen=0");
    assert(nx_usb_input_submit()==-ENOTSUP);
    mode=3;
    nxBatteryLock=&guard;
    for (int fault=0; fault<=12; ++fault) {
        Integration s(2);
        fixture=&s;
        nxPortView={}; nxPortPending=false;
        nxInputView={}; nxInputPending=false;
        nxBatteryReading={};
        auto pump=[&]() { nxPortService(); s.pump(); };
        s.notify(initialUp);
        pump();
        assert(nx_usb_input_submit()==-EAGAIN);
        s.complete();
        nxBatteryReading=Reading::capture(s.live.report);
        pump();
        check("usb_input=idle gen=0 err=0 window_ms=5000");
        assert(!s.inputs && !nx_usb_input_submit());
        check("usb_input=pending gen=0");
        assert(nx_ucsi_submit()==-EBUSY && nx_usb_input_submit()==-EBUSY);
        if (fault==1) {
            tick=1000;
            pump();
            assert(!s.inputs && !nxInputPending && !nx_usb_input_submit());
        }
        if (fault==2) {
            nxBatteryInterrupted();
            check("usb_input=offline");
            assert(!nxInputPending && !s.inputs && nx_usb_input_submit()==-EAGAIN);
            continue;
        }
        pump();
        assert(s.inputs==1 && s.lastInput==1 && s.gets==6 && !s.connectorPackets);
        check("usb_input=running gen=1");
        assert(nx_ucsi_submit()==-EBUSY && nx_usb_input_submit()==-EBUSY);
        if (fault==3) {
            tick=UsbInput::budgetMs;
            pump();
            s.property(1,4900000,true);
        } else if (fault==4) s.property(3,40000,true); // current before voltage
        else if (fault==5) s.property(1,-1,true);
        else if (fault==6) {
            nxBatteryInterrupted();
            s.property(1,4900000,true);
        } else if (fault==7 || fault==11 || fault==12) {
            uint8_t notice[24]={0x0b,0x80,0,0,2,0,0,0,0x13};
            uint8_t usbChange[16]={0x0a,0x80,0,0,2,0,0,0,7,0,0,0,0x32,0,0,0x80};
            uint8_t altChange[32]={0x0c,0x80,0,0,2,0,0,0,0x16};
            if (fault==7) assert(!qcom_glink_send(&s.remote,s.pmic,notice,sizeof notice));
            if (fault==11) assert(!qcom_glink_send(&s.remote,s.pmic,usbChange,sizeof usbChange));
            if (fault==12) assert(!qcom_glink_send(&s.remote,s.pmic,altChange,sizeof altChange));
            s.pump(); pump();
            assert(nx_usb_input_submit()==-EBUSY);
            s.property(1,4900000,true);
            pump();
            check("usb_input=expired gen=1");
            assert(s.inputs==1 && !nx_usb_input_submit());
            continue;
        } else {
            s.property(1, fault==1 ? 0 : 4900000,true);
            tick+=250; pump();
            assert(s.lastInput==3 && s.inputs==2);
            if (fault==8) s.property(1,4900000,true); // duplicate
            else if (fault==9) s.property(3,INT32_MIN,true);
            else {
                s.property(3, fault==1 ? 0 : -225000,true);
                pump();
                check(fault==1 ? "usb_input=ready gen=1 uv=0 ua=0 age_ms=250" :
                                 "usb_input=ready gen=1 uv=4900000 ua=-225000 age_ms=250");
                if (fault==10) s.property(3,-225000,true); // unexpected late duplicate
                else {
                    tick+=3750;
                    check("usb_input=expired gen=1");
                    assert(nxBatteryReading.millivolts()==3980 && nxBatteryReading.milliamps()==-120);
                    tick=5000;
                    assert(nx_usb_input_submit()==-EAGAIN);
                }
            }
        }
        pump();
        if (fault>1) {
            check("usb_input=failed gen=1");
            assert(nx_usb_input_submit()==-EIO);
        }
        const auto count=s.inputs;
        tick=Sample::refreshMs; s.pump(); pump();
        s.complete();
        nxBatteryReading=Reading::capture(s.live.report);
        pump();
        assert(!s.connectorPackets && s.gets==12 && s.inputs==count && !guard.held);
        if (fault>1) assert(nx_usb_input_submit()==-EIO);
        assert(!nx_ucsi_submit() && nx_usb_input_submit()==-EBUSY);
    }
    nxBatteryLock=nullptr; fixture=nullptr; mode=0;
    nxPortView={}; nxPortPending=false; nxBatteryReading={};
    nxInputView={}; nxInputPending=false;
}

// No manual command from the previous cable may leave the worker queue.
static void revokedWindow() {
    mode=3;
    nxBatteryLock=&guard;
    for (unsigned kind=0;kind<3;++kind) for (unsigned pan=0;pan<2;++pan) {
        Integration s(2);
        fixture=&s;
        nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPowerView={};
        nxPanView={}; nxPanPending=nxPortPending=nxInputPending=false;
        nxPowerPending=0;
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            s.pump();
        };
        s.notify(initialUp); s.complete(); pump();
        auto request=[&]() {
            return kind==0 ? nx_ucsi_submit() : kind==1 ? nx_usb_input_submit() :
                   nx_power_sensor_submit(PowerSensors::Cycles);
        };
        assert(!request());
        const uint8_t msg[16]={0x0a,0x80,0,0,2,0,0,0,7,0,0,0,0x32,0,0,0x80};
        const uint8_t detach[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff};
        assert(!qcom_glink_send(&s.remote,s.pmic,pan ? detach : msg,pan ? sizeof detach : sizeof msg));
        pump();
        assert(!nxBatteryReading.publishable() && !nxPortWindow(tick));
        assert(!s.connectorPackets && !s.inputs && !s.powerReads && !guard.held);
        assert(!nxPortPending && !nxInputPending && !nxPowerPending && request()==-EAGAIN);
        tick+=Sample::refreshMs; pump(); s.complete(); pump();
        assert(nxBatteryReading.publishable() && nxPortWindow(tick) && !request());
        tick+=1000; pump();
        assert(!s.connectorPackets && !s.inputs && !s.powerReads);
    }
    nxBatteryLock=nullptr; fixture=nullptr; mode=0;
    nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPowerView={};
}
// Distinguish a quiet PMIC from a valid notification on another port,
// a rejected frame and an event lost after a subsequent disconnect.
static void panHistory() {
    mode=3;
    nxBatteryLock=&guard;
    for(unsigned fault=0; fault<5; ++fault) {
        Integration s(2);
        fixture=&s;
        nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
        nxPanPending=nxPortPending=nxInputPending=false;
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            s.pump();
        };
        auto remote=[&](const uint8_t *p,unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,p,n));
            pump();
        };
        uint8_t dp[32]={12,128,0,0,2,0,0,0,0x16,0,1,255,0,1,3};
        dp[20]=0xc4;
        const uint8_t ack[16]={12,128,0,0,1,0,0,0,0x15};
        char buf[512]{};
        auto check=[&](const char *sought) {
            const unsigned before=wakes;
            const int n=nx_pan_rx_text(buf,sizeof buf);
            assert(n>0 && !guard.held && strstr(buf,sought) && !nx_pan_rx_text(buf,size_t(n)) &&
                   !buf[0] && before==wakes && !s.connectorPackets);
        };
        s.notify(initialUp); s.complete(); pump();
        if (fault==4) {
            // Notification before PAN_EN and receive-intent pressure
            // during the first manual request. The retry is explicit.
            remote(dp,32);
            check("port0=1 early=1");
            auto &intent=s.apps.channel[0].remote[0];
            assert(intent.valid && !intent.busy);
            intent.busy=1;
            assert(!nx_pan_submit()); pump();
            assert(!s.enables && !s.acks && !nxPanView.notices && nxPanView.state==NxPan::Off);
            check("port0=1 early=1");
            intent.busy=0;
            assert(!nx_pan_submit()); pump(); remote(ack,12);
            assert(s.enables==1 && !s.acks && !nxPanView.notices && nxPanView.state==NxPan::Listening);
            check("port0=1 early=1");
            remote(dp,32); remote(ack,16);
            check("port0=2 early=1");
            assert(s.acks==1 && nxPanView.notices==1 && nxPanView.confirmed==1);
            continue;
        }
        assert(!nx_pan_submit()); pump(); remote(ack,12);
        check("last=none");
        dp[12]=1; remote(dp,32); dp[12]=0;
        check("last=foreign");
        assert(!s.acks && !nxAltReading.events && !nxPanView.notices);
        remote(dp,32); remote(ack,16);
        assert(s.acks==1 && nxPanView.confirmed==1 && nxAltReading.hpd);
        check("port0=1 early=0 foreign=1 legacy=0 invalid=0");
        check("svid=ff01 pin=4 hpd=1 irq=1");
        if (fault==0) {
            dp[8]=0x13; remote(dp,24);
            check("last=legacy");
        } else if (fault==1) {
            remote(dp,8);
            check("last=invalid");
        } else if (fault==2) {
            dp[8]=0x17; remote(dp,32);
            check("last=other");
            assert(nxAltReading.hpd && s.acks==1 && nxPanView.state==NxPan::Listening);
            continue;
        } else {
            dp[14]=0; dp[20]=0; remote(dp,32); remote(ack,16);
            check("svid=ff01 pin=0 hpd=0 irq=0");
            assert(s.acks==2 && nxPanView.confirmed==2 && nxPanView.state==NxPan::Listening &&
                   !nxAltReading.hpd && !nxAltReading.mux);
            continue;
        }
        assert(!nxAltReading.hpd && !nxAltReading.mux && nxAltReading.problem==nx_alt::Sample::Frame);
        assert(nxPanView.state==NxPan::Failed && !nxBatteryReading.publishable() && s.acks==1);
    }
    nxBatteryLock=nullptr; fixture=nullptr; mode=0;
    nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
}

// The same PMIC channel carries UCSI, power changes and PAN. Reproduce
// cable swaps (including two frames stamped in the very same millisecond)
// across the real GLINK FIFOs and sysctl/worker interlock.
static void insertions() {
    mode=3;
    nxBatteryLock=&guard;
    enum : unsigned { DuringGet=24, DuringAck, AfterGet, Owed, Flipped, Reassigned, ChangedMux,
                      HpdLow, Detached, SameTime, BadAck, UsbFirst, BellFirst, PanFirstUsb,
                      PanFirstBell, CaseCount };
    for (unsigned fault=0;fault<CaseCount;++fault) {
        Integration s(2);
        fixture=&s;
        nxBatteryReading={};
        nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
        nxPanPending=nxPortPending=nxInputPending=false;
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            s.pump();
        };
        auto remote=[&](const uint8_t *data,unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,data,n));
            pump();
        };
        uint8_t dp[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff,0,1,3};
        dp[20]=0xc4;
        uint8_t ack[16]={0x0c,0x80,0,0,1,0,0,0,0x15};
        uint8_t usb[16]={0x0a,0x80,0,0,2,0,0,0,7,0,0,0,0x32,0,0,0x80};
        uint8_t bell[24]={0x0b,0x80,0,0,2,0,0,0,0x13};
        auto query=[&](uint32_t status, unsigned disturb=0) {
            const unsigned before=s.connectorPackets;
            uint8_t read[64]={0x0b,0x80,0,0,1,0,0,0,0x11,0,0,0,0x10,1};
            uint8_t sent[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
            // A17 command notifications carry CCI in word 3 and the
            // cable orientation in word 4. Exercise both sides and none.
            auto ring=[&](uint32_t cci,unsigned cc) {
                uint8_t msg[24]={0x0b,0x80,0,0,2,0,0,0,0x13};
                for (unsigned i=0;i<4;++i) msg[12+i]=uint8_t(cci>>(8*i));
                msg[16]=uint8_t(cc);
                remote(msg,24);
            };
            const unsigned cc=fault%3;
            constexpr uint32_t done=0x80000900, confirmed=0x20000000;
            auto interrupt=[&]() {
                ++tick;
                remote(dp,32);
                assert(nxPanView.waiting && nxPanView.confirmed==1 && nxAltReading.irqChain);
                remote(ack,16);
                assert(!nxPanView.waiting && nxPanView.confirmed==2);
            };
            assert(!nx_ucsi_submit()); pump();
            remote(read,64);
            if (disturb==4) ring(done|2,cc); // completion plus connector 1
            else if (disturb==5) ring(confirmed,cc); // ACK in GET phase
            else if (disturb==8) ring(done,3);
            else ring(done,cc);
            remote(sent,16);
            if (before && fault==DuringGet) interrupt();
            if (disturb==1) remote(usb,16);
            if (disturb==2) remote(bell,23);
            tick+=20; pump();
            read[17]=9; read[19]=0x80;
            for(unsigned i=0;i<4;++i) read[28+i]=uint8_t(status>>(8*i));
            remote(read,64);
            remote(sent,16);
            if (before && fault==DuringAck) interrupt();
            if (disturb==6) ring(done,cc); // GET in ACK phase
            else if (disturb==7) ring(confirmed,cc==1 ? 2 : 1);
            else ring(confirmed,cc);
            tick+=20; pump();
            if (disturb==3) remote(bell,24);
            read[17]=0; read[19]=0x20;
            remote(read,64);
            assert(s.connectorPackets==before+5 && !guard.held);
        };
        char buf[512]{};
        auto check=[&](const char *word) {
            assert(nx_altmode_text(buf,sizeof buf)>0 && strstr(buf,word) && !guard.held);
        };
        auto cause=[&](const char *word) {
            const unsigned before=wakes;
            const int n=nx_pan_cause_text(buf,sizeof buf);
            assert(n>0 && strstr(buf,word) && !nx_pan_cause_text(buf,size_t(n)) &&
                   !buf[0] && !nx_pan_cause_text(nullptr,0) && wakes==before && !guard.held);
        };
        s.notify(initialUp); s.complete();
        nxBatteryReading=Reading::capture(s.live.report); pump();
        assert(!nx_pan_submit()); pump();
        remote(ack,12); remote(dp,32); remote(ack,12);
        constexpr uint32_t host=0x406b0000;
        query(host);
        assert(nxBatteryReading.publishable());
        check("aux_target=reverse gate=hpd");
        check("qmp_plan=usb3-dp2 usb_data=host qmp_gen=1");
        uint32_t gen=0, value=0;
        assert(nx_ucsi_connection(&gen,&value) && gen==1 && value==host);
        dp[12]=1; remote(dp,32); dp[12]=0;
        usb[12]=0x30; remote(usb,16); usb[12]=0x32;
        check("aux_target=reverse gate=hpd");
        if (fault>=UsbFirst) {
            // Both records in one GLINK poll, same monotonic millisecond.
            // Already-revoked PANs stay invalid until a *new* complete PAN.
            const bool supply=fault==UsbFirst || fault==PanFirstUsb;
            const bool panFirst=fault==PanFirstUsb || fault==PanFirstBell;
            bell[12]=2; bell[16]=1;
            auto enqueue=[&](bool pan) {
                assert(!qcom_glink_send(&s.remote,s.pmic,pan ? dp : supply ? usb : bell,
                                        pan ? 32 : supply ? 16 : 24));
            };
            enqueue(panFirst); enqueue(!panFirst); pump();
            assert(nxAltReading.events==2 && nxAltReading.received==tick && s.acks==2 &&
                   !nxAltReading.irqChain && !nxBatteryReading.publishable());
            remote(ack,16);
            assert(!nx_ucsi_connection(&gen,&value) && nxPanView.confirmed==2);
            if (panFirst) {
                check("reason=change");
                const char *first=supply ? "events=2 reason=usb-change delay_ms=0 gen=1 in_flight=0" :
                    "events=2 reason=ucsi-bell delay_ms=0 gen=1 in_flight=0 cci=00000002 cc=1";
                cause(first);
                ++tick;
                remote(supply ? bell : usb,supply ? 24 : 16);
                cause(first); // do not replace the first invalidator
                remote(dp,32); remote(ack,16);
                cause("events=3 reason=none");
            } else cause("events=2 reason=none");
            check("alt=dp");
            check("gate=ucsi");
            assert(s.connectorPackets==5 && !nxBatteryReading.publishable());
            continue;
        }
        if (fault>=DuringGet) {
            if (fault==DuringGet || fault==DuringAck) {
                query(host);
                assert(nx_ucsi_connection(&gen,&value) && gen==2 && value==host &&
                       s.connectorPackets==10 && s.acks==2 && nxAltReading.events==2);
                check("qmp_plan=usb3-dp2 usb_data=host qmp_gen=2");
                continue;
            }
            const uint64_t original=nxPortView.sampled;
            remote(dp,32);
            assert(nxAltReading.irqChain && nxAltReading.events==2 && nxPanView.waiting &&
                   !nx_ucsi_connection(&gen,&value) && !gen && !value);
            check("gate=ack");
            if (fault==Owed) { ++tick; remote(dp,32); }
            if (fault==BadAck) ack[12]=1;
            remote(ack,16);
            if (fault==BadAck) {
                assert(nxPanView.state==NxPan::Failed && !nxPortView.status &&
                       !nx_ucsi_connection(&gen,&value));
                check("gate=ack");
                continue;
            }
            if (fault==Owed) remote(ack,16);
            else {
                assert(nx_ucsi_connection(&gen,&value) && gen==1 && value==host);
                check("qmp_plan=usb3-dp2 usb_data=host qmp_gen=1");
                if (fault!=SameTime) ++tick;
                if (fault==Flipped) dp[13]=0;
                if (fault==Reassigned) dp[20]=0xc6;
                if (fault==ChangedMux) {dp[14]=2; dp[20]=0xc3;}
                if (fault==HpdLow) dp[20]=4;
                if (fault==Detached) {dp[14]=0; dp[20]=0;}
                remote(dp,32); remote(ack,16);
            }
            assert(s.acks==3 && nxPanView.confirmed==3 && s.connectorPackets==5);
            if (fault==AfterGet) {
                assert(nxAltReading.irqChain && nxPortView.sampled==original &&
                       nx_ucsi_connection(&gen,&value) && gen==1 && value==host);
                check("qmp_plan=usb3-dp2 usb_data=host qmp_gen=1");
                tick=original+nx_ucsi::View::validMs;
                check("gate=ucsi");
            } else assert(!nxAltReading.irqChain && !nxPortView.status);
            assert(!nx_ucsi_connection(&gen,&value));
            continue;
        }
        if (fault==0) remote(usb,16);
        if (fault==1) remote(bell,24);
        if (fault==2) remote(dp,31);
        if (fault==3) { dp[4]=1; remote(dp,32); dp[4]=2; }
        if (fault==4) { bell[16]=3; remote(bell,24); bell[16]=0; }
        if (fault==5) remote(usb,12);
        if (fault>=6 && fault<=8) query(host,fault-5);
        if (fault>=9 && fault<=14) {
            const uint32_t bits[]={1u<<19,1u<<14,1u<<11,1u<<8,1u<<7,1u<<15};
            query(host^bits[fault-9]);
            assert(nx_ucsi_connection(&gen,&value) && value==(host^bits[fault-9]));
            // A CAM-only change is not evidence of a supply transition.
            assert(Reading::capture(s.live.report).publishable()==(fault==12));
        } else if (fault==15) {
            assert(!nx_ucsi_submit());
            assert(!nx_ucsi_connection(&gen,&value) && !gen && !value);
            tick+=1000; pump(); pump();
            assert(!nx_ucsi_connection(&gen,&value) && s.connectorPackets==5);
            check("aux_target=unknown gate=ucsi");
            continue;
        } else if (fault==16) {
            assert(!nx_usb_input_submit()); pump();
            s.property(1,4900000,true); pump(); s.property(3,190000,true); pump();
            assert(nxInputView.fresh(tick) && !nx_usb_input_submit());
            tick+=1000; pump(); pump();
            assert(!nxInputView.fresh(tick) && s.inputs==2);
            continue;
        } else {
            if (fault==17) remote(dp,9);
            if (fault==18) { bell[4]=1; remote(bell,24); bell[4]=2; }
            if (fault>=19) {
                query(host,fault-15);
                assert(!nxBatteryReading.publishable() && nxPortView.phase!=nx_ucsi::View::Ready);
            }
            assert(!nx_ucsi_connection(&gen,&value) && !gen && !value);
        }
        const bool broken=fault==2 || fault==3 || fault==17;
        check(broken || fault==4 || fault==5 || fault==7 || fault==18 || fault==23 ? "reason=frame" : "reason=change");
        assert(!strstr(buf,"qmp_plan=") && !strstr(buf,"aux_target="));
        if (broken) cause("events=1 reason=pan-frame");
        if (fault==4 || fault==7 || fault==18 || fault==23) cause("reason=ucsi-frame");
        if (fault==5) cause("reason=usb-frame");
        if (fault==6) cause("reason=usb-change delay_ms=40 gen=2 in_flight=1");
        if (fault==11) cause("reason=ucsi-status delay_ms=80 gen=2 in_flight=1 cci=20000000 cc=-1 status=406b0800");
        assert(nxAltReading.events==1 && nxAltReading.received==0 &&
               nxAltReading.orientation==2 && !nxAltReading.mux && !nxAltReading.pin &&
               !nxAltReading.hpd && !nxAltReading.irq && !nxAltReading.svid);
        assert(s.acks==1 && nxPanView.confirmed==1 && nxPanView.notices==1);
        if (fault!=12) {
            assert(!nxBatteryReading.publishable() && nx_ucsi_submit()==-EAGAIN);
            tick=Sample::refreshMs; pump(); s.complete(); pump();
        }
        query(host); // a new GET alone cannot revive an old HPD
        check("alt=invalid");
        dp[13]=0; remote(dp,32);
        if (broken) {
            assert(nxPanView.state==NxPan::Failed && s.acks==1);
            check("aux_target=unknown gate=ack");
        } else {
            remote(ack,16); query(host);
            assert(s.acks==2 && nxAltReading.events==2);
            check("aux_target=normal gate=hpd");
        }
        tick=nxBatteryReading.sampledMs+Sample::refreshMs; pump(); s.complete(); pump();
        assert(s.gets==(fault==12 ? 12u : 18u) && s.enables==1 && !s.inputs && !guard.held);
    }
    nxBatteryLock=nullptr; fixture=nullptr; mode=0;
    nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
    nxPanPending=nxPortPending=nxInputPending=false;
}

// The periodic battery and UCSI owners share a FIFO but not reply IDs.
// Delay each property, or drop exactly one from the very first round.
static void independentConnector() {
    mode=3;
    nxBatteryLock=&guard;
    constexpr uint8_t ids[]={4,0,0,7,9,12};
    constexpr int values[]={5100,1,3,3980000,-120000,2325};
    for (unsigned missing=0;missing<=6;++missing) {
        Integration s(2);
        fixture=&s;
        nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
        nxPortPending=nxPanPending=nxInputPending=false;
        auto pump=[&]() {
            s.pump();
            nxBatteryReading=Reading::capture(s.live.report);
            nxPortService();
            s.pump();
        };
        auto remote=[&](const uint8_t *p,unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,p,n));
            pump();
        };
        s.notify(initialUp);
        for (unsigned i=0;i<missing;++i) {
            tick+=1000;
            s.property(ids[i],values[i],i==1);
        }
        if (missing<6) tick+=Sample::requestMs;
        pump();
        const unsigned sent=s.gets;
        if (missing<6) {
            assert(sent==missing+1 && !nxBatteryReading.publishable() && !s.live.timed());
            assert(!nxPortWindow(tick) && nx_usb_input_submit()==-EAGAIN && nx_pan_submit()==-EAGAIN);
            assert(nx_sensors_submit()==-EAGAIN && nx_power_sensor_submit(1)==-EAGAIN);
            assert(!nx_ucsi_submit());
            if (missing==0) workerDelay=1001;
            else if (missing==1) {
                uint8_t usb[16]={0x0a,0x80,0,0,2,0,0,0,7,0,0,0,0x32};
                assert(!qcom_glink_send(&s.remote,s.pmic,usb,sizeof usb));
            } else {
                uint8_t pan[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff};
                assert(!qcom_glink_send(&s.remote,s.pmic,pan,sizeof pan));
            }
            pump();
            assert(!s.connectorPackets && nxPortView.phase==nx_ucsi::View::Expired);
            pump();
        } else {
            assert(nxBatteryReading.publishable() && nxBatteryReading.sampledMs==1000 && tick==6000);
            assert(nxPortWindow(tick)==5000);
        }
        assert(!s.connectorPackets && !nx_ucsi_submit());
        pump();
        assert(s.connectorPackets==1 && s.live.pollMs()==20);
        // An abandoned reply cannot complete the connector request or
        // replace the unavailable battery, even on the exact property.
        if (missing<6) s.property(ids[missing],values[missing],missing==1);
        uint8_t read[64]={0x0b,0x80,0,0,1,0,0,0,0x11,0,0,0,0x10,1};
        uint8_t write[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
        remote(read,64); remote(write,16); tick+=20; pump();
        read[17]=9; read[19]=0x80; read[30]=0x2b; read[31]=0x40;
        remote(read,64); remote(write,16); tick+=20; pump();
        read[17]=0; read[19]=0x20;
        remote(read,64);
        char line[144]{};
        assert(nx_ucsi_text(line,sizeof line)>0 && strstr(line,"ucsi=ready gen=1 version=0110 status=402b0000"));
        assert(bool(strstr(line," diagnostic=1"))==(missing<6));
        assert(s.connectorPackets==5 && s.gets==sent && !s.inputs && !s.enables && !s.powerReads);
        if (missing==6) {
            assert(nxPortWindow(10999)==1 && !nxPortWindow(11000));
            tick=16000; pump();
            assert(s.gets==7);
            continue;
        }
        assert(!nxBatteryReading.publishable() && !nxPortWindow(tick));
        uint32_t gen=0,status=0;
        assert(!nx_ucsi_connection(&gen,&status)); // diagnostics only
        if (missing==0) s.host.hello_received=0;
        if (missing==1) s.host.service_hook(s.host.service_hook_context,&s.host,0x42,0x4a01,2,21,0);
        if (missing==2) s.apps.channel[0].up=0;
        if (missing==3) nxBatteryInterrupted();
        if (missing==4) s.host.data_hook=nullptr;
        if (missing==5) {
            tick+=1000;
            assert(nx_ucsi_submit()==-EAGAIN); // no fresh worker heartbeat
            pump();
            assert(!nx_ucsi_submit());
            s.apps.broken=1;
        }
        s.live.poll(s.apps,false);
        nxPortService();
        assert(nx_ucsi_submit()==-EAGAIN && !s.live.pollMs());
        assert(nx_ucsi_text(line,sizeof line)>0 && strstr(line,"ucsi=offline"));
        assert(s.connectorPackets==5 && s.gets==sent && !nxBatteryReading.publishable());
    }
    // A response at the deadline can move the probe one step ahead of
    // the timer. The value is still too old to be published.
    for (unsigned late=0;late<6;++late) {
        Integration s(2);
        s.notify(initialUp);
        for (unsigned j=0;j<late;++j) s.property(ids[j],values[j],j==1);
        tick=Sample::requestMs-1;
        s.property(ids[late],values[late],late==1,false);
        s.live.poll(s.apps,false);
        assert(qcom_glink_poll(&s.apps)>0);
        ++tick;
        s.live.poll(s.apps,true);
        assert(s.live.connectorOnly() && !s.live.timed() && s.live.report.capacity<0 && s.gets==late+1);
    }
    // Late completion of a send may also straddle the deadline. A
    // timeout without an accepted send is not a property failure.
    for (unsigned delivered=0;delivered<2;++delivered) {
        Integration s(2);
        auto &intent=s.apps.channel[0].remote[0];
        assert(intent.valid && !intent.busy);
        intent.busy=1;
        s.notify(initialUp);
        assert(s.live.report.phase==Sample::AskCapacity);
        if (delivered) intent.busy=0;
        tick=Sample::requestMs-1;
        crossDeadline=true;
        s.live.poll(s.apps,true);
        assert(!crossDeadline && tick==Sample::requestMs);
        assert(qcom_glink_poll(&s.remote)>=0);
        assert(s.live.connectorOnly()==bool(delivered) && s.gets==delivered);
    }
    mode=0; nxBatteryLock=nullptr; fixture=nullptr;
    nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
    nxPanPending=nxPortPending=nxInputPending=false;
}

static void subscriptions() {
    char buf[128]{};
    auto check=[&](const char *expected) {
        int n=nx_pan_text(buf,sizeof buf);
        assert(n>0 && !strcmp(buf,expected) && !guard.held);
    };
    check("pan=offline wait=0 notices=0 confirmed=0 err=0");
    assert(nx_pan_submit()==-ENOTSUP);
    mode=3;
    nxBatteryLock=&guard;
    for(unsigned fault=0; fault<=5; ++fault) {
        Integration s(2);
        fixture=&s;
        auto pump=[&]() { s.pump(); nxPortService(); s.pump(); };
        auto remote=[&](const uint8_t *data, unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,data,n));
            pump();
        };
        nxBatteryReading={};
        nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
        nxPanPending=nxPortPending=nxInputPending=false;
        s.notify(initialUp);
        pump();
        assert(nx_pan_submit()==-EAGAIN);
        s.complete();
        nxBatteryReading=Reading::capture(s.live.report);
        pump();
        check("pan=off wait=0 notices=0 confirmed=0 err=0");
        uint8_t dp[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff,0,1,3};
        dp[20]=0x44;
        uint8_t ack[16]={0x0c,0x80,0,0,1,0,0,0,0x15};
        remote(dp,sizeof dp);
        assert(!s.enables && !s.acks && nxAltReading.hpd && nxAltReading.events==1);
        assert(!nx_pan_submit() && nx_pan_submit()==-EBUSY && nx_ucsi_submit()==-EBUSY);
        check("pan=pending wait=0 notices=0 confirmed=0 err=0");
        if(fault==1) {
            tick=1000; pump();
            assert(!s.enables && !nx_pan_submit());
        }
        pump();
        assert(s.enables==1 && !s.acks && nx_usb_input_submit()==-EBUSY);
        check("pan=enabling wait=1 notices=0 confirmed=0 err=0");
        if(fault==2) {
            tick=5000; pump(); remote(ack,12);
            check("pan=failed wait=0 notices=0 confirmed=0 err=2");
            assert(nx_pan_submit()==-EIO && !s.acks);
            continue;
        }
        dp[12]=1; remote(dp,sizeof dp);
        dp[12]=0; remote(dp,sizeof dp);
        assert(!s.acks && nxAltReading.events==2);
        if(fault==3) ack[12]=1;
        remote(ack,16);
        if(fault==3) {
            check("pan=failed wait=0 notices=1 confirmed=0 err=4");
            assert(!s.acks && nx_pan_submit()==-EIO);
            continue;
        }
        assert(s.acks==1 && nx_pan_submit()==-EALREADY);
        check("pan=listening wait=1 notices=1 confirmed=0 err=0");
        char aux[512]{};
        assert(nx_altmode_text(aux,sizeof aux)>0 && strstr(aux,"aux_target=unknown gate=ack") && !guard.held);
        dp[14]=0; remote(dp,sizeof dp);
        assert(s.acks==1 && !nxAltReading.hpd && !nxAltReading.mux);
        remote(ack,12);
        assert(s.acks==2);
        remote(ack,16);
        check("pan=listening wait=0 notices=2 confirmed=2 err=0");
        int n=nx_altmode_text(aux,sizeof aux);
        assert(n>0 && strstr(aux,"aux_target=isolated gate=no-dp") && !guard.held);
        assert(strstr(aux,"qmp_plan=none usb_data=none qmp_gen=0 applied=0"));
        assert(!nx_altmode_text(aux,size_t(n)) && !aux[0]);
        if(fault==4) {
            nxBatteryInterrupted();
            check("pan=failed wait=0 notices=2 confirmed=2 err=1");
            remote(dp,sizeof dp);
            assert(s.acks==2);
            continue;
        }
        if(fault==5) {
            remote(ack,12);
            check("pan=failed wait=0 notices=2 confirmed=2 err=4");
            continue;
        }
        tick=Sample::refreshMs;
        pump();
        assert(s.gets==7);
        remote(dp,sizeof dp);
        assert(s.acks==3 && !s.inputs && !s.connectorPackets);
        remote(ack,16);
        s.replyRound(); // NO_CONN arrived after the capacity request.
        pump();
        assert(s.live.report.phase==Sample::Waiting && !Reading::capture(s.live.report).publishable());
        assert(s.gets==12 && s.enables==1 && s.acks==3);
        check("pan=listening wait=0 notices=3 confirmed=3 err=0");
        tick+=Sample::refreshMs; pump(); s.complete(); pump();
        assert(s.gets==18 && s.enables==1 && s.acks==3);
    }
    mode=0; nxBatteryLock=nullptr; fixture=nullptr;
    nxBatteryReading={}; nxAltReading={}; nxPortView={}; nxInputView={}; nxPanView={};
    nxPanPending=nxPortPending=nxInputPending=false;
}

static void gaps() {
    mode=3;
    nxBatteryLock=&guard;
    for (unsigned fault=0;fault<4;++fault) {
        Integration s(2);
        fixture=&s;
        nxPortView={};
        nxPortPending=false;
        s.notify(initialUp);
        s.complete();
        nxBatteryReading=Reading::capture(s.live.report);
        nxAltReading.listening=true;
        nxAltReading.events=1;
        nxPortService();
        assert(!nx_ucsi_submit());
        if (fault==1) { nxPortService(); s.pump(); assert(s.connectorPackets==1); }
        if (fault==2) { tick=Sample::refreshMs; s.pump(); assert(s.gets==7); }
        nxBatteryInterrupted();
        uint32_t gen=0, status=0;
        assert(!guard.held && !nxPortPending && !nxAltReading.listening && !nxAltReading.events);
        assert(!nx_ucsi_connection(&gen,&status) && !nxBatteryReading.publishable());
        assert(nxBatteryReading.percent==-1 && nxBatteryReading.usb==-1);
        assert(nx_ucsi_submit()==(fault==1 ? -EIO : -EAGAIN));
        if (fault==2) {
            // A delayed answer must not start the next property request.
            s.property(4, 5000);
            assert(s.gets==7 && s.live.report.phase==Sample::Stopped);
            continue;
        }
        assert(s.live.report.phase==Sample::Waiting);
        tick=fault==3 ? Sample::validityMs : Sample::refreshMs-1;
        s.pump();
        nxPortService();
        assert(s.gets==6 && s.connectorPackets==(fault==1 ? 1u : 0u));
        if (fault==3) { assert(s.live.report.phase==Sample::Expired); continue; }
        ++tick;
        s.pump();
        s.complete();
        nxBatteryReading=Reading::capture(s.live.report);
        nxPortService();
        assert(nxBatteryReading.publishable() && nxBatteryReading.sampledMs==tick);
        assert(nx_ucsi_submit()==(fault==1 ? -EIO : 0));
    }
    fixture=nullptr;
    nxBatteryLock=nullptr;
    mode=0;
    nxPortView={};
    nxPortPending=false;
    nxBatteryReading={};
}

// A preempted worker or absent PMIC receive intent must not retire the
// UCSI owner before any command has reached the PPM. Preserve the same
// GLINK channels, PDR subscription and query generation across refresh.
static void missedWindow() {
    mode=3;
    nxBatteryLock=&guard;
    for (unsigned fault=0;fault<4;++fault) {
        Integration s(2);
        fixture=&s;
        nxPortView={}; nxPortPending=false;
        auto pump=[&]() {
            s.pump(); nxBatteryReading=Reading::capture(s.live.report);
            nxPortService(); s.pump();
        };
        uint8_t read[64]={0x0b,0x80,0,0,1,0,0,0,0x11,0,0,0,0x10,1};
        uint8_t sent[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
        auto answer=[&](const uint8_t *p,unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,p,n));
            pump();
        };
        s.notify(initialUp); s.complete(); pump();
        tick=fault ? 0 : 4999;
        assert(!nx_ucsi_submit());
        if (!fault) {
            // Still timely before releasing the worker lock, but too
            // late for a four-second query when the owner reads time.
            tick+=999; workerDelay=2; pump();
            assert(tick==6000 && !s.connectorPackets && !nxPortView.generation);
        } else {
            auto &intent=s.apps.channel[0].remote[0];
            if (fault>=2) { pump(); assert(s.connectorPackets==1); }
            assert(intent.valid && !intent.busy);
            intent.busy=1;
            if (fault==2) answer(read,sizeof read);
            else pump();
            assert(nxPortView.phase==nx_ucsi::View::Running);
            tick+=nx_ucsi::Query::budgetMs; pump();
            intent.busy=0;
            assert(s.connectorPackets==unsigned(fault>=2) && nxPortView.generation==1);
            if (fault==3) {
                assert(nxPortView.phase==nx_ucsi::View::Failed && nx_ucsi_submit()==-EIO);
                continue;
            }
        }
        assert(nxPortView.phase==nx_ucsi::View::Expired && !nxPortView.error && !nxPortView.status);
        const unsigned old=nxPortView.generation, before=s.connectorPackets;
        tick=Sample::refreshMs; pump(); s.complete(); pump();
        assert(!nx_ucsi_submit()); pump();
        answer(read,sizeof read); answer(sent,sizeof sent); tick+=20; pump();
        read[17]=9; read[19]=0x80; read[30]=0x2b; read[31]=0x40;
        answer(read,sizeof read); answer(sent,sizeof sent); tick+=20; pump();
        read[17]=0; read[19]=0x20;
        answer(read,sizeof read);
        uint32_t gen=0, status=0;
        assert(nx_ucsi_connection(&gen,&status) && gen==old+1 && status==0x402b0000 &&
               s.connectorPackets==before+5 && s.gets==12 && s.messages==1 && !guard.held);
    }
    nxBatteryLock=nullptr; fixture=nullptr; mode=0;
    nxBatteryReading={}; nxPortView={}; nxPortPending=false;
}

static void test() {
    Integration s(2);
    fixture=&s;
    char report[512]{};
    auto check=[&](const char *prefix) {
        int n=nx_ucsi_text(report,sizeof report);
        assert(n>0 && size_t(n)<sizeof report && !strncmp(report,prefix,strlen(prefix)) && !guard.held);
    };
    check("ucsi=offline gen=0");
    assert(nx_ucsi_submit()==-ENOTSUP);
    mode=3;
    assert(nx_ucsi_submit()==-ENOTSUP);
    nxBatteryLock=&guard;
    s.notify(initialUp);
    nxPortService();
    assert(nx_ucsi_submit()==-EAGAIN);
    s.complete();
    nxBatteryReading=Reading::capture(s.live.report);
    nxPortService();
    check("ucsi=idle gen=0");
    assert(!s.connectorPackets && !nx_ucsi_submit());
    check("ucsi=pending gen=0");
    assert(nx_ucsi_submit()==-EBUSY && !s.connectorPackets);
    auto pump=[&]() { nxPortService(); s.pump(); };
    auto expect=[&](unsigned count, unsigned command) {
        uint8_t expected[64]={0x0b,0x80,0,0,1,0,0,0,0x11};
        if (command) {
            expected[8]=0x12;
            expected[20]=command==1 ? 0x12 : 4;
            expected[22]=uint8_t(command);
        }
        assert(s.connectorPackets==count && s.connectorBytes==(command ? 64u : 12u) &&
               !memcmp(s.connectorPacket,expected,s.connectorBytes));
    };
    auto response=[&](unsigned n,uint32_t cci,uint32_t status=0) {
        uint8_t p[64]={0x0b,0x80,0,0,1};
        p[8]=n==16 ? 0x12 : 0x11;
        if (n==64) {
            p[12]=0x10; p[13]=1;
            for(unsigned i=0;i<4;++i) {
                p[16+i]=uint8_t(cci>>(8*i)); p[28+i]=uint8_t(status>>(8*i));
            }
        }
        assert(!qcom_glink_send(&s.remote,s.pmic,p,n));
        s.pump();
        pump();
    };
    uint32_t generation=0,status=0;
    pump(); expect(1,0);
    check("ucsi=running gen=1");
    assert(!nx_ucsi_connection(&generation,&status) && nx_ucsi_submit()==-EBUSY);
    // The firmware can expose the old ACK and then the prior GET for
    // a poll after each WRITE_BUF. Only additional READ_BUFs are due.
    response(64,0x20000000); expect(2,1);
    response(16,0); expect(2,1);
    tick+=250; pump(); expect(3,0);
    response(64,0x20000000); expect(3,0);
    assert(nx_ucsi_submit()==-EBUSY && nx_usb_input_submit()==-EBUSY);
    tick+=50; pump(); expect(4,0);
    response(64,0x80000900,0x402b0000); expect(5,2);
    assert(!nx_ucsi_connection(&generation,&status));
    response(16,0); tick+=250; pump(); expect(6,0);
    response(64,0x80000900,0x402b0000); expect(6,0);
    assert(!nx_ucsi_connection(&generation,&status) && s.gets==6 && s.live.pollMs()==20);
    tick+=50; pump(); expect(7,0);
    response(64,0x20000000);
    check("ucsi=ready gen=1 version=0110 status=402b0000 age_ms=300");
    assert(!strstr(report," step="));
    assert(nx_ucsi_connection(&generation,&status) && generation==1 && status==0x402b0000);
    uint8_t notice[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff};
    notice[12]=1; // Ignore an unrelated port, including its detach.
    assert(!qcom_glink_send(&s.remote,s.pmic,notice,sizeof notice));
    s.pump(); pump();
    assert(nx_ucsi_connection(&generation,&status) && !nxAltReading.events);
    notice[12]=0;
    assert(!qcom_glink_send(&s.remote,s.pmic,notice,sizeof notice));
    s.pump(); pump();
    assert(nxAltReading.events==1 && !nxAltReading.mux);
    check("ucsi=expired gen=1");
    assert(!nx_ucsi_connection(&generation,&status));
    tick=5000;
    assert(nx_ucsi_submit()==-EAGAIN && !guard.held);
    tick=Sample::refreshMs;
    s.pump(); pump();
    assert(nx_ucsi_submit()==-EAGAIN && s.gets==7);
    s.complete();
    nxBatteryReading=Reading::capture(s.live.report);
    pump();
    assert(!nx_ucsi_submit());
    pump(); expect(8,0);
    tick+=nx_ucsi::Query::budgetMs;
    pump();
    const auto timeout="ucsi=failed gen=2 version=0000 err=2 window_ms=1000 "
                       "step=2 elapsed_ms=4000 cci=00000000 get_rx=0 ack_rx=0 reads=0 notify=0 "
                       "bell_type=00000000 bell_cci=00000000";
    check(timeout);
    assert(!strcmp(report,timeout) && !nx_ucsi_connection(&generation,&status) && !generation && !status);
    response(64,0);
    check(timeout);
    assert(nx_ucsi_submit()==-EIO && s.gets==12 && s.connectorPackets==8);
    // Use the full-width counters and the optional diagnostic suffix in
    // the production-sized sysctl buffer. This remains a cached read.
    const auto savedPort=nxPortView;
    const auto savedPhase=nxBatteryReading.phase;
    const auto savedAt=nxPortVerifiedAt;
    nxPortDiagnostic=true;
    nxPortVerifiedAt=tick;
    nxBatteryReading.phase=Sample::Stopped;
    nxPortView.generation=UINT32_MAX;
    nxPortView.version=0x120;
    nxPortView.trace={10,UINT32_MAX,UINT32_MAX,1,1,UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
    const auto full="ucsi=failed gen=4294967295 version=0120 err=2 window_ms=1000 "
                    "step=10 elapsed_ms=4294967295 cci=ffffffff get_rx=1 ack_rx=1 "
                    "reads=4294967295 notify=4294967295 bell_type=ffffffff bell_cci=ffffffff diagnostic=1";
    check(full);
    assert(!strcmp(report,full) && s.connectorPackets==8);
    nxPortDiagnostic=false;
    nxPortVerifiedAt=savedAt;
    nxBatteryReading.phase=savedPhase;
    nxPortView=savedPort;
    tick=2*Sample::refreshMs;
    s.pump();
    assert(s.gets==13 && !s.apps.broken && !s.remote.broken && !guard.held);
    nxBatteryLock=nullptr;
    fixture=nullptr;
}
} // namespace bridge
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
    assert(s.gets == 2 && s.live.report.capacity == 51 && s.live.report.usbOnline == -1);
    reply[8] = 0x32; reply[12] = 0; reply[16] = 1; reply[17] = 0;
    assert(!qcom_glink_send(&s.remote, s.pmic, reply, sizeof reply));
    s.pump();
    assert(s.live.report.phase == Sample::Complete && s.live.report.usbOnline == 1);
    assert(!Reading::capture(s.live.report).publishable());
    tick += 2 * Sample::refreshMs;
    s.pump();
    assert(s.gets == 2 && s.live.report.status == -1 && s.live.report.charging == -1);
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

void withdrawn(const Integration &s) {
    const auto &v = s.live.report;
    assert(!s.live.timed() && !v.maySend && v.capacity == -1 && v.usbOnline == -1);
    assert(v.status == -1 && v.charging == -1 && !v.sampledMs);
    assert(v.voltageUv == INT32_MIN && v.currentUa == INT32_MIN && v.temperatureDeciC == INT32_MIN);
}

// USB changes can arrive between any two property replies, or just
// after the temperature reply in the same RX drain. The wire has no
// transaction numbers, so consume replies without publishing the mix.
void supplyTransitionTests() {
    constexpr uint8_t ids[]={4,0,0,7,9,12};
    constexpr int values[]={5100,1,2,8840000,-188000,2350};
    enum Event : unsigned { Usb, ShortUsb, Ucsi, ShortUcsi, BatteryOnly,
                            Detach, ShortPan, BadMux, OtherPort, Hpd, Flip, Reattach, Count };
    for (unsigned event=0;event<Count;++event) for (unsigned slot=0;slot<=7;++slot) {
        Integration s(2);
        uint8_t pan[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff,0,1,3};
        pan[20]=0x44;
        if (event==Reattach || event==Hpd || event==Flip) {
            // Establish the previous port state before the first GET.
            if (event==Reattach) pan[14]=0;
            assert(!qcom_glink_send(&s.remote,s.pmic,pan,sizeof pan));
            s.pump();
            assert(s.live.altMode().events==1);
            pan[14]=3;
        }
        s.notify(initialUp);
        s.complete();
        tick+=Sample::refreshMs;
        s.pump();
        auto changed=[&]() {
            uint8_t msg[24]={0x0a,0x80,0,0,2,0,0,0,7,0,0,0,0x32,0,0,0x80};
            unsigned n=16;
            if (event==ShortUsb) n=12;
            if (event==Ucsi || event==ShortUcsi) {
                msg[0]=0x0b; msg[8]=0x13; n=event==Ucsi ? 24 : 23;
            }
            if (event==BatteryOnly) msg[12]=0x30;
            if (event>=Detach) {
                if (event==Detach || event==OtherPort) pan[14]=0;
                if (event==OtherPort) pan[12]=1;
                if (event==BadMux) pan[14]=5;
                if (event==Hpd) pan[20]=0xc4;
                if (event==Flip) pan[13]=0;
                assert(!qcom_glink_send(&s.remote,s.pmic,pan,event==ShortPan ? 31 : 32));
            } else assert(!qcom_glink_send(&s.remote,s.pmic,msg,n));
            s.pump();
        };
        auto check=[&]() {
            const auto r=Reading::capture(s.live.report);
            if (event==BatteryOnly || event==OtherPort || event==Hpd) { assert(r.publishable()); return; }
            assert(!r.publishable() && r.percent==-1 && r.usb==-1 && r.status==-1);
            assert(r.uv==INT32_MIN && r.ua==INT32_MIN && r.deciC==INT32_MIN);
        };
        for (unsigned i=0;i<6;++i) {
            if (slot==i) { changed(); check(); }
            s.property(ids[i],values[i],i==1,!(slot==7 && i==5));
            if (i>=slot) check();
        }
        if (slot>=6) changed(); // slot 7 queues the change behind the last reply
        check();
        assert(s.gets==12 && s.live.timed());
        tick+=Sample::refreshMs;
        s.pump();
        check(); // the new request must not resurrect the discarded sample
        s.complete();
        assert(s.gets==18 && s.messages==1);
    }
}

void taperTests() {
    enum { Fixed, Persistent, Timeout, Changed, AtLimit, Initial, LowSoc, OldSoc, Large,
           NotCharging, Disconnected, Hot, Cold, SingleCell, High, OldConflict, Withdrawn,
           MilliZero, NoCurrent, OtherPan, Count };
    for (unsigned test=0;test<Count;++test) {
        Integration s(2);
        s.notify(initialUp);
        ++tick;
        auto &v=s.live.report;
        auto change=[&]() {
            uint8_t msg[16]={0x0a,0x80,0,0,2,0,0,0,7,0,0,0,0x32,0,0,0x80};
            assert(!qcom_glink_send(&s.remote,s.pmic,msg,sizeof msg));
            s.pump();
            assert(!Reading::capture(v).publishable() && v.capacity==-1);
        };
        if (test==Initial) {
            s.taper(-25000);
            assert(s.gets==6 && v.phase==Sample::Complete && !Reading::capture(v).publishable());
            continue;
        }
        s.taper(test==OldConflict?-1000:0, test==OldSoc?9700:9800);
        const auto old=v;
        assert(s.gets==6 && v.phase==Sample::Complete);
        if (test==Withdrawn) change();
        if (test==OtherPan) {
            uint8_t pan[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff,0,1,3};
            pan[20]=0x44;
            assert(!qcom_glink_send(&s.remote,s.pmic,pan,sizeof pan));
            s.pump();
            assert(s.live.altMode().events==1);
        }
        tick+=Sample::refreshMs;
        s.pump();
        assert(s.gets==7);
        s.taper(test==AtLimit?-45000:test==Large?-45001:test==MilliZero?-999:test==NoCurrent?0:-25000,
                test==LowSoc?9700:10000,test==Disconnected?0:1,test==NotCharging?2:1,
                test==SingleCell?4350000:test==High?9000001:8723000,test==Hot?4210:test==Cold?490:3230);
        if (test>AtLimit) {
            assert(s.gets==12 && v.phase==Sample::Complete);
            continue;
        }
        assert(s.gets==13 && v.phase==Sample::AwaitCapacity && v.capacity==old.capacity &&
               v.currentUa==old.currentUa && v.voltageUv==old.voltageUv &&
               v.sampledMs==old.sampledMs && v.completedMs==old.completedMs);
        if (test==Timeout) {
            tick+=Sample::requestMs;
            s.pump();
            assert(s.gets==13 && v.phase==Sample::Stopped && !Reading::capture(v).publishable());
            continue;
        }
        if (test==Changed) change();
        tick+=31;
        s.taper(test==Persistent?-26000:0,9900,1,1,8699000);
        assert(s.gets==18);
        if (test==Changed) {
            assert(v.capacity==-1 && !Reading::capture(v).publishable());
            continue;
        }
        assert(v.phase==Sample::Complete && v.capacity==99 && v.voltageUv==8699000 &&
               v.sampledMs==tick && v.completedMs==tick &&
               Reading::capture(v).publishable()==(test!=Persistent));
        tick+=Sample::refreshMs-1; s.pump();
        assert(s.gets==18);
    }
}
void periodicTests() {
    Integration s(2);
    s.notify(initialUp);
    assert(s.gets == 1 && s.messages == 1);
    auto &v = s.live.report;
    // Distinguish status from USB online even though they share property ID 0.
    // Keep all fields from the last success together until the next one.
    const int states[] = {3, 1, 4, 2, 0, 1};
    for (unsigned round = 0; round < 6; ++round) {
        const unsigned base = 6 * round;
        assert(s.gets == base + 1 && v.phase == Sample::AwaitCapacity);
        tick += 10;
        const uint64_t received = tick;
        const auto previous = v;
        s.property(4, 5099 + int(round) * 100);
        s.property(0, 1, true);
        assert(s.gets == base + 3);
        s.property(0, 1, true); // delayed USB reply
        s.property(0, 7); // invalid Linux status
        assert(s.gets == base + 3);
        s.property(0, states[round]);
        tick += 100;
        s.property(7, 4012000 + int(round) * 1000);
        s.property(9, -123456);
        assert(s.gets == base + 6 && v.capacity == previous.capacity &&
               v.status == previous.status && v.voltageUv == previous.voltageUv &&
               v.sampledMs == previous.sampledMs && v.usbOnline == previous.usbOnline);
        s.property(12, 2425);
        assert(s.gets == base + 6 && v.phase == Sample::Complete && s.messages == 1);
        assert(v.capacity == 51 + int(round) && v.usbOnline == 1 && v.status == states[round]);
        assert(v.charging == (states[round] == 0 ? -1 : int(states[round] == 1)));
        assert(v.sampledMs == received && v.voltageUv == 4012000 + int(round) * 1000 &&
               v.currentUa == -123456 && v.temperatureDeciC == 243);
        tick += Sample::refreshMs - 1;
        s.pump();
        assert(s.gets == base + 6 && v.phase == Sample::Complete);
        ++tick;
        s.pump();
    }
    s.apps.broken = 1;
    s.live.poll(s.apps, false);
    withdrawn(s);
    for (unsigned i = 0; i < 6; ++i) {
        Integration stalled(2);
        stalled.notify(initialUp);
        stalled.complete();
        tick += Sample::refreshMs;
        stalled.pump();
        const uint8_t ids[] = {4, 0, 0, 7, 9, 12};
        const int32_t values[] = {4100, 0, 2, 4010000, 430000, -50};
        for (unsigned j = 0; j < i; ++j) stalled.property(ids[j], values[j], j == 1);
        assert(stalled.gets == 7 + i && stalled.live.report.capacity == 51);
        tick += Sample::requestMs;
        stalled.property(ids[i], values[i], i == 1);
        withdrawn(stalled);
        tick += Sample::validityMs;
        stalled.pump();
        assert(stalled.gets == 7 + i && stalled.messages == 1);
    }
    Integration aged(2);
    aged.notify(initialUp);
    aged.complete();
    tick = Sample::validityMs;
    aged.pump();
    assert(aged.live.report.phase == Sample::Expired && aged.gets == 6);
    withdrawn(aged);
    Integration lost(2);
    lost.notify(initialUp);
    lost.complete();
    lost.host.service_hook(lost.host.service_hook_context, &lost.host, 0x42, 0x4a01, 2, 21, 0);
    lost.pump();
    withdrawn(lost);
}
} // namespace

int main() {
    registryTests();
    sampleTests();
    integrationTests();
    periodicTests();
    taperTests();
    supplyTransitionTests();
    bridge::powerSensors();
    bridge::inputs();
    bridge::panHistory();
    bridge::insertions();
    bridge::independentConnector();
    bridge::revokedWindow();
    bridge::subscriptions();
    bridge::gaps();
    bridge::missedWindow();
    bridge::test();
    bridge::sensors();
    bridge::sensorTrials();
    bridge::sensorRenewal();
}
