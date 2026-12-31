// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J red switch. Read two existing GPIO inputs. No pin, interrupt,
// power or performance changes. The manual reader never emits an event.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#endif

namespace nx_game {
// HyperOS4 DTBO 14, fragment 61, gpio_keys_nubia/game_sw: TLMM 17/85.
// Kalama's 0xf000000 + kalama_groups[].ctl_reg is equivalent to
// mainline SM8550's 0xf100000 + 0x1000 * pin. GPIO_IN_OUT is at +4.
constexpr uint64_t address17 = 0x0f111000, address85 = 0x0f155000;

// The vendor DT requests 30 ms. Match the longer 50 ms used by
// KFCheems/nx729j-mainline-linux scripts/nx-gamesw.c. Six observations
// can reject sampled changes, but cannot exclude edges between samples.
constexpr unsigned intervalMs = 10, intervals = 5;
enum class State { Unavailable, Busy, Invalid, Config, Changed, Equal, Ok };

struct Snapshot {
    State state = State::Unavailable;
    uint32_t cfg17 = 0, cfg85 = 0;
    unsigned bit17 = 0, bit85 = 0;

    int report(char *text, unsigned size) const {
        if (!text || !size) return -EINVAL;
        text[0] = 0;
        const char *status;
        const char *position = "unknown";
        switch (state) {
        case State::Busy: return -EBUSY;
        case State::Invalid: status = "invalid"; break;
        case State::Config: status = "config"; break;
        case State::Changed: status = "changed"; break;
        case State::Equal: status = "equal"; break;
        case State::Ok:
            status = "ok";
            position = bit17 ? "down" : "up";
            break;
        default: return -EIO;
        }
        const bool stable = state == State::Ok || state == State::Equal;
        const int n = snprintf(text, size,
            "GAME st=%s pos=%s gpio17=%s gpio85=%s cfg17=%03x cfg85=%03x",
            status, position, stable ? (bit17 ? "1" : "0") : "na",
            stable ? (bit85 ? "1" : "0") : "na", cfg17, cfg85);
        if (n > 0 && unsigned(n) < size) return n;
        text[0] = 0;
        return -EOVERFLOW;
    }
};

// SM8550 PINGROUP, msm_pinmux_set_mux. A shared pad is a TLMM GPIO
// only with BOTH EGPIO_PRESENT and EGPIO_ENABLE. Strong pull-up (13)
// is meaningful only with pull-up (3). Never fix up pad settings here.
constexpr bool input(uint32_t cfg) {
    constexpr unsigned shared = (1u<<11) | (1u<<12), strong = 1u<<13;
    return !(cfg & ~(0x1c3u | shared | strong)) &&
           (!(cfg & shared) || (cfg & shared) == shared) &&
           (!(cfg & strong) || (cfg & 3u) == 3u);
}

template<class Window>
Snapshot contacts(Window &a,Window &b,const Snapshot *prior=nullptr) {
    const uint32_t ca=a.read(0), cb=b.read(0);
    if (ca==~0u || cb==~0u) return {State::Invalid,ca,cb};
    if (prior && (ca!=prior->cfg17 || cb!=prior->cfg85)) return {State::Changed,ca,cb};
    if (!input(ca) || !input(cb)) return {State::Config,ca,cb};
    const uint32_t x=a.read(4), y=b.read(4);
    // Bit 1 is the output latch. The input level occupies bit 0.
    if ((x|y)&~3u) return {State::Invalid,ca,cb};
    const uint32_t midB=b.read(0), midA=a.read(0);
    if (midA==~0u || midB==~0u) return {State::Invalid,midA,midB};
    if (ca!=midA || cb!=midB) return {State::Changed,midA,midB};
    // The contacts sit in separate TLMM windows. Bracket the two
    // observations and read in reverse order to catch a torn pair.
    const uint32_t y2=b.read(4), x2=a.read(4);
    if ((x2|y2)&~3u) return {State::Invalid,ca,cb};
    const uint32_t endA=a.read(0), endB=b.read(0);
    if (endA==~0u || endB==~0u) return {State::Invalid,endA,endB};
    if (ca!=endA || cb!=endB || ((x^x2)&1u) || ((y^y2)&1u) ||
        (prior && ((x&1u)!=prior->bit17 || (y&1u)!=prior->bit85)))
        return {State::Changed,endA,endB};
    return {((x^y)&1u)?State::Ok:State::Equal,ca,cb,x&1u,y&1u};
}

template<class Window, class Pause>
Snapshot sample(Pause pause) {
    Window a,b;
    if (!a.open(address17) || !b.open(address85)) return {};
    Snapshot s;
    for (unsigned i=0;i<=intervals;++i) {
        if (i && !pause(intervalMs)) return {State::Busy};
        s=contacts(a,b,i?&s:nullptr);
        if (s.state!=State::Ok && s.state!=State::Equal) break;
    }
    return s;
}

// The side-key thread contributes one observation per pass. Never
// sleep on that thread. Suppress boot, wake and discontinuity edges.
struct Edges {
    enum Position : unsigned { Unknown, Up, Down };
    Position stable=Unknown, candidate=Unknown;
    uint64_t last=0, since=0, lastPair=0;
    unsigned count=0;
    Position next(const Snapshot &s,uint64_t now) {
        if (now<=last || now-last>40 || now-lastPair>250) *this={};
        last=now;
        if (s.state!=State::Ok || s.bit17>1 || s.bit85>1 || s.bit17==s.bit85) {
            candidate=Unknown; count=0;
            if (s.state!=State::Changed && s.state!=State::Equal) stable=Unknown;
            return Unknown;
        }
        lastPair=now;
        const Position value=s.bit17?Down:Up;
        if (candidate!=value) {candidate=value; since=now; count=1;return Unknown;}
        if (count<=intervals) ++count;
        if (count<=intervals || now-since<intervals*intervalMs || stable==value) return Unknown;
        const auto old=stable;
        stable=value;
        return old==Unknown?Unknown:value;
    }
};

// DTBO 14 fragments 62, 64, 75 and 76. Match a complete route, not
// just an address: both motors use 0x5a and the right bus also has TFA.
struct Route {
    unsigned controller, address, irq, reset;
};
constexpr Route shoulder[] = {{0x880000,0x12,62,0}, {0x98c000,0x13,63,0}};
constexpr Route motor[] = {{0x994000,0x5a,9,61}, {0x990000,0x5a,8,60}};
constexpr bool match(Route actual, Route expected) {
    return actual.controller == expected.controller && actual.address == expected.address &&
           actual.irq == expected.irq && actual.reset == expected.reset;
}

// DTBO 14, fragments 70 and 71: AW22xxx @ 0x6a, GPIO14 reset.
// Only GPIO_CFG (+0) is observed, including all ownership bits. Do
// not read IN_OUT, INTR_CFG, INTR_STATUS or any of the I2C engines.
constexpr unsigned accessoryPins[] = {shoulder[0].irq, shoulder[1].irq,
    motor[0].irq, motor[0].reset, motor[1].irq, motor[1].reset, 14};
template<class Window, class Busy>
int accessoryStatus(char *text, unsigned size, Busy busy) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    constexpr unsigned count = sizeof accessoryPins / sizeof *accessoryPins;
    static_assert(count == 7, "update accessory report");
    Window pins[count];
    uint32_t cfg[count] = {};
    for (unsigned i = 0; i < count; ++i) {
        if (busy()) return -EBUSY;
        if (!pins[i].open(0x0f100000ull + 0x1000ull * accessoryPins[i])) return -EIO;
    }
    for (unsigned i = 0; i < count; ++i) {
        if (busy()) return -EBUSY;
        cfg[i] = pins[i].read(0);
        if (cfg[i] == ~0u) return -EIO;
    }
    bool changed = false;
    int n = 0;
    // Reverse order to bracket the set. Stop at the first change and
    // do not report a mixed snapshot as a stable configuration.
    for (unsigned i = count; i-- > 0;) {
        if (busy()) return -EBUSY;
        const uint32_t after = pins[i].read(0);
        if (after == ~0u) return -EIO;
        if (after != cfg[i]) {
            changed = true;
            n = snprintf(text, size, "ACCESSORY st=changed gpio=%u before=%08x after=%08x applied=0",
                         accessoryPins[i], cfg[i], after);
            break;
        }
    }
    if (busy()) { text[0] = 0; return -EBUSY; }
    if (!changed) n = snprintf(text, size,
        "ACCESSORY st=stable gpio62=%08x gpio63=%08x gpio9=%08x gpio61=%08x "
        "gpio8=%08x gpio60=%08x gpio14=%08x applied=0",
        cfg[0],cfg[1],cfg[2],cfg[3],cfg[4],cfg[5],cfg[6]);
    if (n <= 0 || unsigned(n) >= size) { text[0] = 0; return -EOVERFLOW; }
    return n;
}

// AW96205, channel zero. No Linux WST/scan-mode writes and no read of
// the clear-on-read IRQ source. The caller must already own a configured
// bus and an active sensor. No transport is opened by the switch query.
struct Shoulder {
    enum State { Unavailable, Identity, Changed, Invalid, Ok, Unconfigured } state = Unavailable;
    // aw9620x.ko aw9620x_read_chipid and nx-vmouse _init_chip. The value
    // 0x20001f00 quoted in the README also occurs as the first little-endian
    // word of the FW payload. It is not one of the vendor's chip IDs.
    static constexpr uint32_t chip = 0x20226205;
    unsigned stage = 0; // 0 released, 1 contact, 2 firm. Only valid for Ok.
    int baseline = 0, diff = 0;
};
constexpr int signedQ10(uint32_t word) {
    // Match an arithmetic shift without relying on signed right shift.
    return int(word >> 10) - ((word & 0x80000000u) ? 0x400000 : 0);
}
template<class Read>
Shoulder sampleShoulder(unsigned side, Route route, Read read) {
    if (side >= 2 || !match(route,shoulder[side])) return {};
    auto get = [&](uint16_t reg, uint32_t &value) {
        const uint8_t index[2] = {uint8_t(reg>>8),uint8_t(reg)};
        uint8_t data[4] = {};
        if (read(route,index,data) != 4) return false;
        value = uint32_t(data[0])<<24 | uint32_t(data[1])<<16 |
                uint32_t(data[2])<<8 | data[3];
        return true;
    };
    uint32_t id, scan, before, base, diff, after, endScan;
    if (!get(0xff00,id)) return {};
    if (id != Shoulder::chip) return {Shoulder::Identity};
    if (!get(0x1a00,scan)) return {};
    // Both vendor SAR nodes select channel 0 and both register tables
    // specify 0x101. AOT may affect bits 8..15. Do not initiate a scan.
    if (scan == ~0u) return {Shoulder::Invalid};
    if ((scan & 255u) != 1u) return {Shoulder::Unconfigured};
    if (!get(0x1a18,before) || !get(0x1a80,base) || !get(0x1a84,diff) ||
        !get(0x1a18,after) || !get(0x1a00,endScan) || !get(0xff00,id)) return {};
    if (id != Shoulder::chip) return {Shoulder::Identity};
    if (before == ~0u || after == ~0u || endScan == ~0u || base == ~0u) return {Shoulder::Invalid};
    if (before != after || scan != endScan) return {Shoulder::Changed};
    // aw9620x_irq_handle_func accepts threshold pairs 0, 1 and 3.
    // Threshold 2 alone is inconsistent and must not cause a firm press.
    if ((before & 0x101u)==0x100u) return {Shoulder::Invalid};
    return {Shoulder::Ok, (before & 0x100) ? 2u : before & 1u, signedQ10(base), signedQ10(diff)};
}
} // namespace nx_game
