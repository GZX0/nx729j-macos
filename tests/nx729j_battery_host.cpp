// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fixed wire fixtures are independent of the encoder. Both GLINK endpoints
// use the production C implementation with in-memory FIFOs.
#include "../package/NxBatteryRead.h"
#include "../package/NxBatteryProbe.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nx_battery;
constexpr uint8_t capacityGet[] = {
    0x0a, 0x80, 0, 0, 1, 0, 0, 0, 0x30, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0
};
constexpr uint8_t usbGet[] = {
    0x0a, 0x80, 0, 0, 1, 0, 0, 0, 0x32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};
constexpr uint8_t capacityReply[] = {
    0x0a, 0x80, 0, 0, 1, 0, 0, 0, 0x30, 0, 0, 0, 4, 0, 0, 0, 0xeb, 0x13, 0, 0, 0, 0, 0, 0
};
constexpr uint8_t usbReply[] = {
    0x0a, 0x80, 0, 0, 1, 0, 0, 0, 0x32, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0
};
static_assert(bytes == 24);

void reject(Query q, const uint8_t *data, size_t length) {
    uint32_t out = 0xdeadbeef;
    assert(!reply(q, data, length, &out) && out == 0xdeadbeef);
}

void check(Query q, const uint8_t (&get)[24], const uint8_t (&response)[24], uint32_t expected) {
    uint8_t frame[26];
    uint8_t *const message = frame + 1;  // Deliberately unaligned.
    memset(frame, 0xa5, sizeof frame);
    assert(!request(q, nullptr, bytes));
    for (size_t n = 0; n <= bytes + 1; ++n) {
        if (n == bytes) continue;
        assert(!request(q, message, n));
        reject(q, response, n);
    }
    const Query invalid[] = {Query(6), Query(0x30), Query(UINT32_MAX)};
    for (auto unknown : invalid) {
        assert(!request(unknown, message, bytes));
        reject(unknown, response, bytes);
    }
    for (auto b : frame) assert(b == 0xa5);
    assert(request(q, message, bytes) && !memcmp(message, get, bytes));
    assert(frame[0] == 0xa5 && frame[25] == 0xa5);

    memcpy(message, response, bytes);
    uint32_t out = UINT32_MAX;
    assert(reply(q, message, bytes, &out) && out == expected);
    reject(q, nullptr, bytes);
    assert(!reply(q, message, bytes, nullptr));
    reject(q == Query::Capacity ? Query::UsbOnline : Query::Capacity, message, bytes);
    // All bytes of owner, type, opcode, property and result are significant.
    for (size_t i = 0; i < bytes; ++i) {
        if (i >= 16 && i < 20) continue;
        message[i] ^= 0x80;
        reject(q, message, bytes);
        message[i] ^= 0x80;
    }
    assert(!memcmp(message, response, bytes));
}

void detailMessages() {
    struct Example { Query query; uint8_t property; int32_t wire, decoded; };
    const Example examples[] = {
        {Query::Status, 0, 0, 0}, {Query::Status, 0, 1, 1}, {Query::Status, 0, 4, 4},
        {Query::Voltage, 7, 3846000, 3846000}, {Query::Current, 9, -215000, -215000},
        {Query::Temperature, 12, 2845, 285}, {Query::Temperature, 12, -155, -16},
        {Query::Temperature, 12, 2844, 284},
        {Query::UsbVoltage, 1, 4900000, 4900000}, {Query::UsbVoltage, 1, 0, 0},
        {Query::UsbCurrent, 3, -225000, -225000}, {Query::UsbCurrent, 3, 0, 0},
    };
    for (const auto &example : examples) {
        uint8_t get[24] = {0x0a, 0x80, 0, 0, 1, 0, 0, 0, 0x30};
        uint8_t response[24];
        const bool usb = example.query == Query::UsbVoltage || example.query == Query::UsbCurrent;
        if (usb) get[8] = 0x32;
        memcpy(response, get, sizeof get);
        get[16] = response[12] = example.property;
        for (unsigned i = 0; i < 4; ++i) response[16 + i] = uint8_t(uint32_t(example.wire) >> (8 * i));
        check(example.query, get, response, uint32_t(example.decoded));
        reject(Query::UsbOnline, response, sizeof response); // status also uses ID 0
        memset(response + 16, 0, 4);
        response[19] = 0x80;
        reject(example.query, response, sizeof response);
        memset(response+16, 0xff, 4);
        response[19] = 0x7f;
        reject(example.query, response, sizeof response);
        memset(response+16, 0, 4);
        if (usb) {
            memset(response+16, 0xff, 4);
            if (example.query == Query::UsbVoltage) reject(example.query, response, sizeof response);
            response[19] = 0x7f;
            reject(example.query, response, sizeof response);
        }
        if (example.query == Query::Status) {
            response[19] = 0; response[16] = 5;
            reject(example.query, response, sizeof response);
        }
    }
}

struct Fifo {
    uint32_t head = 0, tail = 0;
    uint8_t data[1024] = {};
    QcomGlinkFifo view() { return {&head, &tail, data, sizeof data}; }
};

struct Pair {
    Fifo toDsp, toHost;
    QcomGlink host{}, dsp{};
    Probe probe{};
    QcomGlinkChannel *channel = nullptr;
    uint8_t storage[64] = {};
    bool gotCapacity = false, gotUsb = false;

    static void receive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t n) {
        auto &pair = *static_cast<Pair *>(context);
        assert(channel == pair.channel && n == bytes);
        // No subscriptions, writes, OEM messages or repeat GETs.
        if (!memcmp(data, capacityGet, bytes)) {
            assert(!pair.gotCapacity);
            pair.gotCapacity = true;
        } else {
            assert(!memcmp(data, usbGet, bytes) && !pair.gotUsb);
            pair.gotUsb = true;
        }
    }

    void run(unsigned count = 12) {
        while (count--) {
            assert(qcom_glink_poll(&host) >= 0);
            probe.step(host);
            assert(qcom_glink_poll(&dsp) >= 0);
            assert(!host.dropped && !dsp.dropped && !host.unknown_opens && !dsp.unknown_opens);
        }
    }

    void open(unsigned intents = 1, uint64_t (*now)() = nullptr) {
        qcom_glink_init(&host, toDsp.view(), toHost.view(), nullptr, nullptr);
        qcom_glink_init(&dsp, toHost.view(), toDsp.view(), nullptr, nullptr);
        assert(probe.capacity == -1 && probe.online == -1);
        for (unsigned adsp = 0; adsp <= 3; ++adsp)
            for (unsigned battery = 0; battery <= 3; ++battery)
                if (adsp != 2 || (battery != 1 && battery != 2)) {
                    Probe inactive{};
                    assert(!inactive.start(host, adsp, battery));
                    assert(host.next_lcid == 1);
                }
        assert(probe.start(host, 2, 1, now));
        assert(!probe.start(host, 2, 1) && host.next_lcid == 2);
        run();
        assert(host.version_agreed && dsp.version_agreed && !host.channel[0].initiator);
        assert(!host.channel[0].up && !dsp.rx_data);
        const QcomGlinkClient client = {nullptr, receive};
        channel = qcom_glink_channel(&dsp, "PMIC_RTR_ADSP_APPS", sizeof storage, intents,
                                     storage, &client, this, 1);
        assert(channel);
        run();
        assert(channel->up && host.channel[0].up);
    }

    template<size_t N> void send(const uint8_t (&data)[N], unsigned length = N) {
        const unsigned before = host.rx_data;
        assert(length <= sizeof data);
        assert(qcom_glink_send(&dsp, channel, data, length) == QcomGlinkOk);
        run();
        assert(host.rx_data == before + 1);
    }

    void close() {
        // GLINK exposes no close sender. Append a remote CLOSE and let the
        // actual control path complete the handshake and reopen the channel.
        const uint8_t message[] = {QCOM_GLINK_CLOSE, 0, uint8_t(channel->lcid),
                                   uint8_t(channel->lcid >> 8), 0, 0, 0, 0};
        assert(qcom_glink_tx_avail(&dsp.tx) >= sizeof message);
        for (uint8_t b : message) {
            toHost.data[toHost.head] = b;
            toHost.head = (toHost.head + 1) % sizeof toHost.data;
        }
        run(1);
        assert(!host.channel[0].up);
    }
};

void passiveAltMode() {
    Pair pair{};
    assert(!strcmp(pair.probe.alt.state(0), "offline"));
    pair.open(1, []() -> uint64_t { return 19; });
    const auto &alt = pair.probe.alt;
    assert(!strcmp(alt.state(19), "no-events"));
    // Port 0, reversed, 4 lanes, Pin C, HPD high + IRQ, header SVID=DP.
    uint8_t wire[32] = {0x0c,0x80,0,0, 2,0,0,0, 0x16,0,0x01,0xff,
                        0,1,2,0, 0,0,0,0, 0xc3};
    pair.send(wire, 31);
    const unsigned bad[] = {0,4,8,12};
    for (unsigned i : bad) {
        wire[i] ^= 0x20;
        pair.send(wire);
        wire[i] ^= 0x20;
    }
    assert(!alt.events && !alt.fresh(19));
    pair.send(wire);
    assert(alt.events == 1 && alt.fresh(19) && !strcmp(alt.state(19), "dp"));
    assert(alt.mux == 2 && alt.pin == 3 && alt.orientation == 1 && alt.svid == 0xff01 && alt.hpd && alt.irq);
    assert(!alt.fresh(18) && alt.fresh(19 + nx_alt::Sample::freshnessMs - 1));
    assert(!strcmp(alt.state(19 + nx_alt::Sample::freshnessMs), "expired"));
    pair.send(capacityReply); // Still completes the GET that was outstanding.
    wire[13] = 0; wire[14] = 3; wire[20] = 4;
    pair.send(wire);
    assert(alt.events == 2 && alt.orientation == 0 && alt.pin == 4 && !alt.hpd && !alt.irq);
    assert(!strcmp(alt.state(19), "dp-hpd-low"));
    wire[20] = 0xc4;
    pair.send(wire);
    assert(alt.events == 3 && alt.hpd && alt.irq && !strcmp(alt.state(19), "dp"));
    wire[20] = 0x84; // IRQ without HPD invalidates the preceding high.
    pair.send(wire);
    assert(alt.events == 4 && !alt.fresh(19) && !strcmp(alt.state(19), "invalid") && !alt.hpd && !alt.irq);
    wire[13] = 0xff; wire[14] = 0; wire[20] = 0xc3;
    pair.send(wire);
    assert(!strcmp(alt.state(19), "disconnected") && alt.orientation == 2 && !alt.hpd && !alt.irq && !alt.pin);
    wire[10] = wire[11] = 0; wire[13] = 1; wire[14] = 1; wire[18] = 1; wire[19] = 0xff;
    pair.send(wire);
    assert(!strcmp(alt.state(19), "usb") && !alt.svid && !alt.hpd && !alt.pin);
    pair.send(usbReply);
    assert(pair.probe.capacity == 51 && pair.probe.online == 1 && pair.dsp.rx_data == 2);
    pair.close();
    assert(!alt.listening && !alt.fresh(19) && !strcmp(alt.state(19), "offline"));
}

void altModeTransitions() {
    using Event = nx_alt::Sample;
    uint8_t frame[33] = {0x0c,0x80,0,0, 2,0,0,0, 0x16,0,0x01,0xff,
                         0,1,2,0, 0,0,0,0, 0xc3};
    Event s{};
    char text[256];
    auto output = [&](uint64_t now) {
        const int n = s.format(text, sizeof text, now, snprintf);
        assert(n > 0 && size_t(n) == strlen(text));
        char exact[256];
        assert(s.format(exact, n+1, now, snprintf) == n && !strcmp(text, exact));
        assert(!s.format(exact, n, now, snprintf) && !exact[0]);
    };
    assert(!s.observe(frame, 32, 1) && !s.events && !s.format(nullptr, 1, 1, snprintf));
    s.listening = true;
    assert(s.observe(frame, 32, 1) && s.fresh(1));
    assert(!s.observe(nullptr, 32, 2));
    for (unsigned n=0; n <= 33; ++n) if (n != 32) assert(!s.observe(frame, n, 2));
    constexpr unsigned unrelated[] = {0,1,2,3,4,5,6,7,8,12};
    for (unsigned i : unrelated) {
        frame[i] ^= 1;
        assert(!s.observe(frame, 32, 2));
        frame[i] ^= 1;
    }
    output(2);
    assert(strstr(text,"events=1 age_ms=1 orientation=reverse") &&
           strstr(text,"pin=3 hpd=1 irq_event=1 dp_mux_lanes=4"));
    // Every extended-data value, both directions, both DP mux settings.
    // Unassigned, legacy A/B, lane mismatches and IRQ alone cannot be
    // presented as a live display or retain any old IRQ indication.
    for (unsigned mode=2; mode<=3; ++mode) {
        frame[14] = uint8_t(mode);
        for (unsigned byte=0; byte<256; ++byte) {
            frame[20] = uint8_t(byte);
            const unsigned pin = byte & 63u;
            const bool assigned = mode == 2 ? (pin == 3 || pin == 5) : (pin == 4 || pin == 6);
            const bool irq = byte & 128u, hpd = byte & 64u;
            const bool usable = assigned && (!irq || hpd);
            for (unsigned reverse=0; reverse<=1; ++reverse) {
                frame[13] = uint8_t(reverse);
                assert(s.observe(frame,32,3) && s.fresh(3) == usable);
                assert(!strcmp(s.state(3),usable ? hpd ? "dp" : "dp-hpd-low" : "invalid"));
                output(3);
                if (usable) {
                    assert(s.orientation == reverse && s.pin == pin && s.hpd == hpd && s.irq == irq);
                    assert(strstr(text,mode == 2 ? "dp_mux_lanes=4" : "dp_mux_lanes=2"));
                } else {
                    assert(!s.mux && !s.svid && !s.hpd && !s.irq && !s.pin && s.orientation == 2);
                    assert(strstr(text, assigned ? "reason=irq" : "reason=pin") && !strstr(text,"hpd="));
                }
            }
        }
    }
    frame[20] = 0xc4;
    for (unsigned orientation=2; orientation<256; ++orientation) {
        frame[13] = uint8_t(orientation);
        assert(s.observe(frame,32,4) && !s.fresh(4) && s.problem == Event::Orientation);
    }
    frame[13] = 1;
    for (unsigned mode=0; mode<256; ++mode) {
        frame[14] = uint8_t(mode);
        for (unsigned sid=0; sid<=1; ++sid) {
            frame[10] = uint8_t(sid);
            frame[11] = sid ? 0xff : 0;
            frame[18] = 1; frame[19] = 0xff; // Body cannot select DP.
            frame[20] = mode == 3 ? 0xc4 : 0xc3;
            assert(s.observe(frame,32,5));
            if (!mode) {
                assert(!strcmp(s.state(5), "disconnected") && s.orientation == 2);
            } else if (mode > 4) assert(s.problem == Event::Mux);
            else if ((mode == 2 || mode == 3) != bool(sid)) assert(s.problem == Event::Svid);
            else if (sid) {
                assert(!strcmp(s.state(5),"dp") && s.hpd && s.irq);
                continue;
            } else assert(!strcmp(s.state(5), mode == 1 ? "usb" : "tunnel"));
            assert(!s.pin && !s.hpd && !s.irq);
        }
    }
    s.events = UINT32_MAX;
    frame[14] = 2;
    assert(s.observe(frame,32,6) && s.events == 1 && s.fresh(6));
    assert(s.hpd && s.irq);
    frame[20] = 0x43;
    assert(s.observe(frame,32,7) && s.hpd && !s.irq);
    output(7+Event::freshnessMs);
    assert(!strcmp(text, "alt=expired port=0 events=2"));
    output(6);
    assert(!strstr(text,"hpd="));
    s.listening=false;
    output(7);
    assert(!strcmp(text, "alt=offline port=0 events=2"));
}

void exchange(bool online) {
    Pair pair{};
    pair.open();
    assert(pair.gotCapacity && !pair.gotUsb && pair.probe.capacity == -1 && pair.probe.online == -1);
    pair.send(usbReply);  // Unsolicited until the second GET.
    pair.send(capacityReply, 23);
    uint8_t bad[24];
    memcpy(bad, capacityReply, bytes);
    bad[0] ^= 1;
    pair.send(bad);
    bad[0] ^= 1;
    bad[12] ^= 1;
    pair.send(bad);
    bad[12] ^= 1;
    bad[20] = 1;
    pair.send(bad);
    bad[20] = 0;
    bad[16] = 0x11;
    bad[17] = 0x27;  // 100.01%
    pair.send(bad);
    assert(!pair.gotUsb && pair.probe.capacity == -1 && pair.probe.online == -1);
    pair.send(capacityReply);
    assert(pair.probe.capacity == 51 && pair.gotUsb && pair.probe.online == -1);
    memcpy(bad, capacityReply, bytes);
    bad[16] = bad[17] = 0;
    pair.send(bad);  // A late capacity reply cannot replace a completed sample.
    assert(pair.probe.capacity == 51 && pair.probe.online == -1);
    uint8_t usb[24];
    memcpy(usb, usbReply, bytes);
    usb[16] = uint8_t(online);
    pair.send(usb);
    usb[16] ^= 1;
    pair.send(usb);
    pair.run(256);
    assert(pair.probe.capacity == 51 && pair.probe.online == int(online));
    assert(pair.dsp.rx_data == 2);
}

void interrupted() {
    Pair broken{};
    broken.open();
    broken.host.broken = 1;
    broken.probe.step(broken.host);
    assert(broken.probe.phase == Probe::Stopped);
    Probe another{};
    assert(!another.start(broken.host, 2, 1));

    Pair silent{};
    silent.open();
    assert(silent.gotCapacity && !silent.gotUsb);
    silent.run(256);
    assert(silent.dsp.rx_data == 1 && silent.probe.capacity == -1 && silent.probe.online == -1);
    silent.send(capacityReply);
    silent.run(256);
    assert(silent.dsp.rx_data == 2 && silent.probe.capacity == 51 && silent.probe.online == -1);
    silent.close();
    silent.run();
    silent.send(usbReply);
    assert(silent.probe.online == -1 && silent.dsp.rx_data == 2);

    Pair waiting{};
    waiting.open(0);  // No remote intent yet. No request has been delivered.
    assert(!waiting.dsp.rx_data);
    waiting.close();
    waiting.channel->intent_count = 1;
    waiting.run(32);
    assert(waiting.channel->up && !waiting.dsp.rx_data);
    waiting.send(capacityReply);
    waiting.send(usbReply);
    assert(waiting.probe.capacity == -1 && waiting.probe.online == -1 && !waiting.dsp.rx_data);

    Pair delayed{};
    delayed.open(0);
    assert(!delayed.dsp.rx_data);
    delayed.channel->intent_count = 1;
    delayed.run();
    assert(delayed.gotCapacity && delayed.dsp.rx_data == 1);
    delayed.send(capacityReply);
    delayed.send(usbReply);
    assert(delayed.dsp.rx_data == 2 && delayed.probe.capacity == 51 && delayed.probe.online == 1);
}
}  // namespace

int main() {
    using namespace nx_battery;
    check(Query::Capacity, capacityGet, capacityReply, 51);  // 50.99%, rounded as in A17.
    check(Query::UsbOnline, usbGet, usbReply, 1);
    detailMessages();
    uint8_t message[24];
    uint32_t value = UINT32_MAX;
    memcpy(message, capacityReply, bytes);
    for (unsigned raw = 0; raw <= 10000; ++raw) {
        message[16] = uint8_t(raw);
        message[17] = uint8_t(raw >> 8);
        assert(reply(Query::Capacity, message, bytes, &value) && value == raw / 100 + (raw % 100 >= 50));
    }
    ++message[16];  // 100.01% must fail before rounding.
    reject(Query::Capacity, message, bytes);
    memset(message + 16, 0xff, 4);
    reject(Query::Capacity, message, bytes);
    memcpy(message, usbReply, bytes);
    message[16] = 0;
    assert(reply(Query::UsbOnline, message, bytes, &value) && value == 0);
    message[16] = 2;
    assert(reply(Query::UsbOnline, message, bytes, &value) && value == 1);
    message[16] = 0;
    message[19] = 0x80;
    reject(Query::UsbOnline, message, bytes);
    memset(message+16, 0xff, 4);
    reject(Query::UsbOnline, message, bytes);
    message[19] = 0x7f;
    reject(Query::UsbOnline, message, bytes);
    exchange(false);
    exchange(true);
    passiveAltMode();
    altModeTransitions();
    interrupted();
}
