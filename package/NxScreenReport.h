// SPDX-License-Identifier: BSD-2-Clause-Patent
// GT9916R panel contacts to a HID Digitizer / Touch Screen.
// See the HID Usage Tables and the OnePlus Pad 2 Pro TouchScreenHid.h
// and TouchNative.h for the fixed finger collections and Untouch convention.
#pragma once
#include "NxGoodix.h"

namespace nxscreen {
constexpr unsigned bytes = 1 + 6 * nxgoodix::kContacts;
static_assert(bytes == 61, "one report ID and ten absolute finger slots");

// Both stock BF068 RM692H0 panel nodes specify 71 by 157 mm. With SI
// centimeters and exponent -2 the physical maxima are 710 and 1570.
constexpr uint8_t header[] = {0x05,0x0d, 0x09,0x04, 0xa1,0x01, 0x85,0x01};
// Apple Clang 17 can keep the conditional reference to two variable
// template specializations incomplete if the array bound is inferred.
constexpr unsigned fingerBytes = 71;
template<unsigned Width, unsigned Height>
constexpr uint8_t finger[fingerBytes] = {
    0x05,0x0d, 0x09,0x22, 0xa1,0x02,                         // Finger
    0x15,0x00, 0x25,0x01, 0x35,0x00, 0x45,0x00, 0x55,0x00, 0x65,0x00,
    0x09,0x42, 0x09,0x32, 0x09,0x47, 0x09,0x34,               // Tip, Range, Valid, Untouch
    0x75,0x01, 0x95,0x04, 0x81,0x02, 0x81,0x03,               // 4 flags + 4 pad bits
    0x09,0x51, 0x26,0xff,0x00, 0x75,0x08, 0x95,0x01, 0x81,0x02, // Contact ID
    0x05,0x01, 0x26,0xff,0x7f, 0x75,0x10, 0x65,0x11, 0x55,0x0e,
    0x09,0x30, 0x46,uint8_t(Width),uint8_t(Width >> 8), 0x81,0x02,
    0x09,0x31, 0x46,uint8_t(Height),uint8_t(Height >> 8), 0x81,0x02, 0xc0
};
constexpr unsigned descriptorBytes = sizeof header + nxgoodix::kContacts * fingerBytes + 1;

// Repeat the selected collection directly into the HID descriptor buffer.
template<class Buffer> bool writeDescriptor(Buffer &out, bool landscape) {
    const uint8_t *item = landscape ? finger<1570,710> : finger<710,1570>;
    if (out.writeBytes(0, header, sizeof header) != sizeof header) return false;
    unsigned at = sizeof header;
    for (unsigned i = 0; i < nxgoodix::kContacts; ++i) {
        if (out.writeBytes(at, item, fingerBytes) != fingerBytes) return false;
        at += fingerBytes;
    }
    constexpr uint8_t end = 0xc0;
    return out.writeBytes(at, &end, 1) == 1;
}

struct Router {
private:
    unsigned held = 0;
    struct Position { uint16_t x, y; } last[nxgoodix::kContacts] = {};

    static uint16_t axis(unsigned value, unsigned size) {
        // The controller may also report the inclusive outer boundary.
        return uint16_t(value >= size ? 32767u : value * 32767u / (size - 1));
    }
    void emit(uint8_t *out, unsigned next, bool cancelling) const {
        out[0] = 1;
        for (unsigned id = 0; id < nxgoodix::kContacts; ++id) {
            uint8_t *slot = out + 1 + id * 6;
            const unsigned bit = 1u << id;
            if (!((held | next) & bit)) {
                for (unsigned j = 0; j < 6; ++j) slot[j] = 0;
                continue;
            }
            // Tip + In Range + Valid while down. A lift keeps only Valid,
            // the same contact identifier and the previous position.
            slot[0] = cancelling ? 0x0f : ((next & bit) ? 0x07 : 0x04);
            slot[1] = uint8_t(id + 1);
            slot[2] = uint8_t(last[id].x);
            slot[3] = uint8_t(last[id].x >> 8);
            slot[4] = uint8_t(last[id].y);
            slot[5] = uint8_t(last[id].y >> 8);
        }
    }
public:
    bool active() const { return held != 0; }
    bool update(const nxgoodix::Point *points, unsigned n, uint8_t *out, bool landscape = false) {
        if (!out || n > nxgoodix::kContacts || (n && !points) || (!n && !held)) return false;
        unsigned next = 0;
        for (unsigned i = 0; i < n; ++i) {
            const unsigned id = points[i].id;
            if (id >= nxgoodix::kContacts || (next & (1u << id))) return false;
            next |= 1u << id;
        }
        for (unsigned i = 0; i < n; ++i) {
            const auto &p = points[i];
            const uint16_t x = axis(p.x, 17856), y = axis(p.y, 39680);
            // USB port on the right. Store display coordinates once so
            // cancel and lift reuse the last position without rotating again.
            last[p.id] = landscape ? Position{y, uint16_t(32767u - x)} : Position{x, y};
        }
        emit(out, next, false);
        held = next;
        return true;
    }
    // The caller sends this report before update(nullptr, 0, out) for the
    // actual lift. No finger is released or reused during cancellation.
    bool cancel(uint8_t *out) const {
        if (!out || !held) return false;
        emit(out, held, true);
        return true;
    }
};
} // namespace nxscreen
