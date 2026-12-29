// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8550B, SID 7, eUSB2 repeater at 0xfd00. Linux 6.18.66
// phy-qcom-eusb2-repeater.c and NX729J HyperOS4 fragment 2, referenced
// by fragment 19. These are signal parameters, not VBUS or regulator votes.
#pragma once
#include <stdint.h>

namespace nx_eusb2 {
struct Tune {
    uint8_t current = 0, squelch = 0, preemphasis = 0;
    bool operator==(const Tune &other) const {
        return current == other.current && squelch == other.squelch && preemphasis == other.preemphasis;
    }
    const char *name() const;
};
constexpr Tune vendor{0x0a, 0x03, 0x04}, mainline{0x08, 0x03, 0x05};
inline const char *Tune::name() const {
    return *this == vendor ? "nx729j" : *this == mainline ? "linux" : "other";
}
template<class Read>
inline bool tuning(Read read, Tune &out) {
    Tune t{};
    if (!read(0x51, t.current) || !read(0x54, t.squelch) || !read(0x57, t.preemphasis)) return false;
    out = t;
    return true;
}

enum Result : int { Ready=0, Access=-1, Identity=-2, Configuration=-3, Timeout=-4, Verify=-5, Changed=-6 };
// Apply only while the caller owns both rails, the stopped controller,
// role, and EE0 channel. A failed operation is never re-issued. The caller
// must keep the controller quiescent on ANY error, including a partial pair.
template<class Own, class Read, class Write, class Delay>
inline Result configure(bool initialize, bool host, Own owns, Read input, Write output, Delay delay) {
    auto read = [&](uint8_t reg, uint8_t &value) {
        return owns() && input(reg, value) && owns();
    };
    auto write = [&](uint8_t reg, uint8_t value) {
        return owns() && output(reg, value) && owns();
    };
    uint8_t type=0, sub=0, enable=0, status=0;
    if (!read(4,type) || !read(5,sub)) return Access;
    if (type!=0x0b || sub!=0x0e) return Identity;
    if (!read(0x46,enable)) return Access;
    if (enable!=0 && enable!=0x80) return Configuration;
    const bool cold = enable==0;
    if (cold) {
        if (!initialize) return Configuration;
        if (!write(0x46,0x80) || !write(0x51,vendor.current) || !write(0x54,vendor.squelch) ||
            !write(0x57,vendor.preemphasis)) return Access;
    }
    // Check RPTR_OK before the role-specific clock workaround. A warm
    // handoff must preserve an already tuned, working repeater.
    for (unsigned i=0; ; ++i) {
        if (!read(8,status)) return Access;
        if (status==0xff) return Configuration;
        if (status & 0x80) break;
        if (i==50) return Timeout;
        delay(10);
    }
    Tune first{}, end{};
    if (!tuning(read,first) || !read(0x46,enable)) return Access;
    if (enable!=0x80 || (cold && !(first==vendor))) return Verify;
    if (!(first==mainline) && !(first==vendor)) return Configuration;
    uint8_t force=0, value=0;
    if (!read(0xe8,force) || !read(0xed,value)) return Access;
    if ((force | value) & ~0x40u) return Configuration;
    const uint8_t expected = host ? 0x40 : 0;
    // A previous host can leave both 19.2 MHz force bits set through
    // disconnect. Do not reset or cycle the shared repeater supplies.
    if (force!=expected || value!=expected) {
        if (!write(0xe8,expected) || !write(0xed,expected)) return Access;
    }
    if (!read(0xe8,force) || !read(0xed,value)) return Access;
    if (force!=expected || value!=expected) return Verify;
    if (!tuning(read,end) || !read(8,status) || !read(0x46,enable)) return Access;
    if (!(first==end) || status==0xff || !(status&0x80) || enable!=0x80) return Changed;
    return Ready;
}
} // namespace nx_eusb2
