// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/NxWcd.h"
#include <assert.h>

using namespace nx_audio::wcd;

struct Master {
    uint32_t version = 0x02000000, link = 1, pending = 0, bank = 0, status = 0;
    uint32_t id[12][2]{};
    void attach(unsigned n, uint32_t raw, unsigned kind = 1) {
        assert(n >= 1 && n <= 11);
        status &= ~(3u << (2*n));
        status |= kind << (2*n);
        id[n][0] = raw;
        id[n][1] = 0x0d;
    }
};
struct Fake {
    Master in, out;
    unsigned reads = 0, fail = 0, lose = 0, flip = 0, badRead = 0;
    uint64_t epoch = 7;
    Fake(unsigned play = 7, unsigned rec = 3) {
        out.attach(play, 0x01170224);
        in.attach(rec, 0x01170223);
        in.bank = 1;
    }
    bool held(uint64_t e) const { return e && epoch == e; }
    bool read(uint32_t master, unsigned off, uint32_t &v) {
        assert(epoch == 7 && (master == rx || master == tx));
        ++reads;
        Master &m = master == rx ? out : in;
        switch (off) {
            case 0: v = m.version; break;
            case 0x5064: v = m.link; break;
            case 0x5000: v = m.pending; break;
            case 0x104c: v = m.bank; break;
            case 0x1090: v = m.status; break;
            default: {
                assert(off >= 0x538 && off <= 0x58c && !(off & 3));
                unsigned dev = (off - 0x530) / 8;
                assert(((m.status >> (2 * dev)) & 3) == 1);
                v = m.id[dev][(off >> 2) & 1];
            }
        }
        if (reads == lose) epoch++;
        if (reads == flip) v ^= 1;
        if (reads == badRead) v = UINT32_MAX;
        return fail != reads;
    }
};
static void numbers() {
    static_assert(identity(0x01170224, 13) == UINT64_C(0x240217010d00));
    static_assert(identity(0x01170223, 13) == UINT64_C(0x230217010d00));
    constexpr unsigned capture[] = {0,2,2,3,4,0,0};
    for (unsigned i=0; i<7; ++i) {
        assert(masterPort(rx,i) == (i <= 5 ? i : 0));
        assert(masterPort(tx,i) == capture[i]);
        assert(!masterPort(0x6b10000, i));
    }
    for (unsigned a=1; a<=11; ++a) for (unsigned b=1; b<=11; ++b) {
        Pair p;
        Fake bus(a, b);
        // Other peripherals can be enumerated first, especially on TX.
        if (b > 1) bus.in.attach(1, 0x15170229);
        assert(p.bind(bus, 7) == Result::Ok);
        for (unsigned ch=1; ch<=3; ++ch) {
            Route r{};
            assert(p.route(bus, Stream::Headphones, ch, r) == Result::Ok);
            assert(r.device == a && r.master == rx && r.channels == ch && r.slavePort == 1 &&
                   r.masterPort == 1 && r.inactiveBank == 1 && r.epoch == 7);
            assert(p.route(bus, Stream::Adc12, ch, r) == Result::Ok);
            assert(r.device == b && r.master == tx && r.channels == ch && r.slavePort == 1 &&
                   r.masterPort == 2 && r.inactiveBank == 0 && r.epoch == 7);
        }
    }
}

static void reject() {
    Fake bus;
    Pair pair;
    Route route{};
    assert(!pair.bound());
    assert(pair.bind(bus, 0) == Result::NoClockGrant && pair.bind(bus, 6) == Result::NoClockGrant);
    assert(!bus.reads);
    assert(pair.bind(bus, 7) == Result::Ok);
    const unsigned n = bus.reads;
    assert(n == 48);
    for (unsigned i=1; i<=n; ++i) for (unsigned k=0; k<4; ++k) {
        Fake changed;
        assert(pair.bind(changed, 7) == Result::Ok);
        changed.reads = 0;
        (k==0 ? changed.fail : k==1 ? changed.flip : k==2 ? changed.lose : changed.badRead) = i;
        route.epoch = 99; route.device = 7;
        assert(pair.route(changed, Stream::Headphones, 3, route) != Result::Ok);
        assert(!pair.bound() && !route.epoch && !route.device);
        if (k != 1) assert(changed.reads == i);
    }
    auto error = [&](Fake &b, Result wanted) {
        assert(pair.bind(b, 7) == wanted && !pair.bound());
    };
    for (unsigned k=0; k<2; ++k) {
        Fake mock;
        auto &m = k ? mock.in : mock.out;
        m.status = 0;
        error(mock,Result::Missing);
        m.attach(1, k ? 0x01170224 : 0x01170223);
        error(mock,Result::WrongBus);
        m.attach(1, k ? 0x01170223 : 0x01170224);
        m.id[1][1] = 0x10d;
        error(mock,Result::WrongBus);
        m.id[1][1] = 0x1000d;
        error(mock,Result::BadId);
        m.id[1][1] = 0xd;
        m.attach(11, m.id[1][0]);
        error(mock,Result::Ambiguous);
        m.status = 8;
        error(mock,Result::BusState);
        m.status = 12;
        error(mock,Result::BusState);
        m.status = (1u<<24)|4;
        error(mock,Result::BusState);
        m.status = 4;
        for (unsigned bit=0; bit<32; ++bit) {
            m.pending = 1u<<bit;
            error(mock,Result::Pending);
        }
        m.pending = 0;
        m.link = 0;
        error(mock,Result::NoFrames);
        m.link = 1;
        m.version = 0x01070000;
        error(mock,Result::Revision);
    }
    assert(pair.bind(bus, 7) == Result::Ok);
    assert(pair.route(bus, Stream::Adc12, 0, route) == Result::InvalidChannel && !route.epoch);
    assert(pair.route(bus, Stream::Adc12, 4, route) == Result::InvalidChannel && !route.epoch);
    assert(pair.route(bus, Stream(255), 3, route) == Result::InvalidChannel && !route.epoch);
    // A new address on the TX bus must invalidate a pending RX route too.
    bus.in.status = 0; bus.in.attach(9, 0x01170223);
    assert(pair.route(bus, Stream::Headphones, 3, route) == Result::Changed && !pair.bound());
    assert(!route.device && !route.epoch && !route.master && !route.masterPort);
    assert(pair.bind(bus, 7) == Result::Ok);
    bus.out.bank ^= 1;
    assert(pair.route(bus, Stream::Adc12, 1, route) == Result::Changed && !pair.bound());
    assert(pair.bind(bus, 7) == Result::Ok);
    bus.epoch++;
    assert(pair.route(bus, Stream::Adc12, 1, route) == Result::NoClockGrant && !pair.bound());
}
int main() {
    numbers();
    reject();
}
