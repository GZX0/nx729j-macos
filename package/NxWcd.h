// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCD9385 on the NX729J. Linux v6.18.66 drivers/soundwire/{qcom,bus}.c,
// sound/soc/codecs/wcd938x-sdw.c, KFCheems fcd37871 and A17 DTBO14.
// Enumeration only, with no FIFO reads, IRQ acknowledgement or codec writes.
#pragma once
#include <stdint.h>

namespace nx_audio::wcd {
constexpr unsigned reset = 108;
constexpr uint32_t rx = 0x06ad0000, tx = 0x06d30000;
constexpr unsigned devices = 11;

// SWRM stores DevId0..3 in its first word and DevId4..5 in its second.
// On the wire version[47:44]=2, unique[43:40]=4 (RX) / 3 (TX),
// MIPI manufacturer=0x0217, part=0x010d, class=0. The UID is *not*
// the device number assigned by the bus during this enumeration.
constexpr uint64_t identity(uint32_t first, uint32_t second) {
    return (uint64_t(first & 255) << 40) | (uint64_t((first >> 8) & 255) << 32) |
           (uint64_t((first >> 16) & 255) << 24) | (uint64_t(first >> 24) << 16) |
           ((second & 255) << 8) | ((second >> 8) & 255);
}
constexpr uint64_t rxId = identity(0x01170224, 0x000d), txId = identity(0x01170223, 0x000d);
static_assert(rxId == UINT64_C(0x240217010d00) && txId == UINT64_C(0x230217010d00));
constexpr uint8_t masterPort(uint32_t base, unsigned slavePort) {
    // Ports are 1-based. An unavailable channel must never fall back
    // to the first free master port. Both analog TX pairs use port 2.
    constexpr uint8_t capture[] = {0, 2, 2, 3, 4};
    return base == rx && slavePort <= 5 ? uint8_t(slavePort) :
           base == tx && slavePort <= 4 ? capture[slavePort] : 0;
}

enum class Result : uint8_t {
    Ok, NoClockGrant, Read, Revision, NoFrames, Pending, BusState, BadId,
    WrongBus, Ambiguous, Missing, Changed, InvalidChannel
};
enum class Stream : uint8_t { Headphones, Adc12 };

struct Endpoint {
    uint32_t attached;
    uint8_t device, bank;
    bool same(const Endpoint &b) const {
        return device == b.device && bank == b.bank && attached == b.attached;
    }
};
struct Route {
    uint64_t epoch;
    uint32_t master;
    uint8_t device, slavePort, masterPort, channels, inactiveBank;
};

namespace detail {
struct Sample {
    Endpoint ep;
    uint64_t ids[devices];
    bool same(const Sample &other) const {
        if (!ep.same(other.ep)) return false;
        for (unsigned i = 0; i < devices; ++i)
            if (ids[i] != other.ids[i]) return false;
        return true;
    }
};

// Caller serializes both masters, holds the codec rail, reset and PRM
// clock leases for their entire use and advances epoch on any detach,
// hot reset, lost vote or event. Never infer ownership from a register.
template<class Bus>
Result scan(Bus &bus, uint64_t epoch, uint32_t base, Sample &s) {
    s = {};
    auto read = [&](unsigned reg, uint32_t &word) {
        word = UINT32_MAX;
        return bus.held(epoch) && bus.read(base, reg, word) && word != UINT32_MAX && bus.held(epoch);
    };
    auto status = [&](Endpoint &ep) {
        uint32_t version, link, irq, bank, devicesWord;
        if (!read(0, version)) return Result::Read;
        if (version != 0x02000000) return Result::Revision;
        if (!read(0x5064, link)) return Result::Read;
        if (!(link & 1)) return Result::NoFrames;
        if (!read(0x5000, irq)) return Result::Read;
        // Require the master driver to handle ALL outstanding events.
        // In particular attach, state changes, FIFO errors and reset.
        if (irq) return Result::Pending;
        if (!read(0x104c, bank) || !read(0x1090, devicesWord)) return Result::Read;
        if (devicesWord & 0xff000003u) return Result::BusState;
        ep.attached = devicesWord;
        ep.bank = uint8_t(bank & 1);
        return Result::Ok;
    };
    auto rc = status(s.ep);
    if (rc != Result::Ok) return rc;
    for (unsigned dev = 1; dev <= devices; ++dev) {
        const auto state = (s.ep.attached >> (2 * dev)) & 3;
        if (!state) continue;
        if (state != 1) return Result::BusState; // alert or reserved
        uint32_t lo, hi;
        if (!read(0x530 + dev * 8, lo) || !read(0x534 + dev * 8, hi)) return Result::Read;
        const auto id = identity(lo, hi);
        if ((hi >> 16) || !id || id == UINT64_C(0xffffffffffff)) return Result::BadId;
        for (unsigned n = 0; n < dev - 1; ++n)
            if (s.ids[n] == id) return Result::Ambiguous;
        s.ids[dev - 1] = id;
        if (id == (base == rx ? rxId : txId)) {
            s.ep.device = uint8_t(dev);
        } else if ((id & UINT64_C(0x00ffffffff00)) == UINT64_C(0x000217010d00)) {
            // Same part with a different UID, version or class is not
            // a substitute, even if another candidate is also present.
            return Result::WrongBus;
        }
    }
    Endpoint after{};
    rc = status(after);
    if (rc != Result::Ok) return rc;
    if (after.bank != s.ep.bank || after.attached != s.ep.attached) return Result::Changed;
    return s.ep.device ? Result::Ok : Result::Missing;
}
} // namespace detail

// Re-enumerate before returning any route. A failed refresh revokes both
// endpoints, and a changed attachment cannot inherit an old stream.
class Pair {
    detail::Sample playbackState{}, captureState{};
    uint64_t generation = 0;
public:
    void clear() { generation = 0; playbackState = {}; captureState = {}; }
    bool bound() const { return generation != 0; }
    template<class Bus>
    [[nodiscard]] Result bind(Bus &bus, uint64_t epoch) {
        clear();
        if (!epoch || !bus.held(epoch)) return Result::NoClockGrant;
        detail::Sample a{}, b{}, verify{};
        auto r = detail::scan(bus, epoch, rx, a);
        if (r == Result::Ok) r = detail::scan(bus, epoch, tx, b);
        if (r == Result::Ok) r = detail::scan(bus, epoch, tx, verify);
        if (r == Result::Ok && !verify.same(b)) r = Result::Changed;
        if (r == Result::Ok) r = detail::scan(bus, epoch, rx, verify);
        if (r == Result::Ok && (!verify.same(a) || !bus.held(epoch))) r = Result::Changed;
        if (r != Result::Ok) return r;
        playbackState = a;
        captureState = b;
        generation = epoch;
        return Result::Ok;
    }

    template<class Bus>
    [[nodiscard]] Result route(Bus &bus, Stream stream, unsigned channels, Route &out) {
        out = {};
        if (!generation || !bus.held(generation)) { clear(); return Result::NoClockGrant; }
        if ((stream != Stream::Headphones && stream != Stream::Adc12) || !channels || channels > 3)
            return Result::InvalidChannel;
        Pair fresh;
        const auto r = fresh.bind(bus, generation);
        if (r != Result::Ok || !playbackState.same(fresh.playbackState) ||
            !captureState.same(fresh.captureState) || !bus.held(generation)) {
            clear();
            return r == Result::Ok ? Result::Changed : r;
        }
        const bool playback = stream == Stream::Headphones;
        const Endpoint &ep = playback ? playbackState.ep : captureState.ep;
        const auto base = playback ? rx : tx;
        // The first WCD slave port carries HPH-L/R or ADC1/2. These
        // are the unambiguous 1:1 masks in both vendor and Linux maps.
        // Do not arm ADC3/4 or merge their masks into the ADC1/2 port.
        out = {generation, base, ep.device, 1, masterPort(base, 1), uint8_t(channels), uint8_t(ep.bank ^ 1)};
        return Result::Ok;
    }
};
} // namespace nx_audio::wcd
