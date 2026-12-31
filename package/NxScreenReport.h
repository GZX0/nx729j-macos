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

// Opt-in translation for applications that scroll on a direct one-finger
// drag but ignore a parallel two-finger stroke. No wheel or pointer events.
// Keep a real finger as the anchor: the midpoint may be on another control.
struct VerticalPan {
    using Point = nxgoodix::Point;
    enum Action { Direct, Begin, Move, Finish, Abort };
    Point anchor{}, current{};
private:
    enum State { Idle, Single, Pair, Native, Scrolling } state = Idle;
    Point other{}, lastAnchor{}, lastOther{};
    uint64_t began = 0, last = 0;
    static constexpr int lateralLimit = 24 * 16, maxStep = 192 * 16;
    bool movingEarly = false;
    int drift = lateralLimit;
    static int mag(int n) { return n < 0 ? -n : n; }
    static int distance(const Point &a, const Point &b) {
        int dx = mag(a.x - b.x), dy = mag(a.y - b.y);
        return dx > dy ? dx : dy;
    }
    static int lateral(const Point &p, const Point &origin, bool landscape) {
        return landscape ? p.y - origin.y : p.x - origin.x;
    }
    bool stale(uint64_t ms) const { return ms < last || ms - last > 120; }
    void track(const Point &a, const Point &b, bool landscape) {
        // A two-finger vertical stroke must never generate a lateral
        // single-finger drag. Lock display X before the router rotates.
        current = a;
        if (landscape) current.y = anchor.y;
        else current.x = anchor.x;
        lastAnchor = a;
        lastOther = b;
    }
    Action native() { state = Native; return Direct; }
public:
    bool scrolling() const { return state == Scrolling; }
    Action step(const Point *p, unsigned n, bool landscape, uint64_t ms) {
        if (!n) {
            Action action = Direct;
            if (state == Scrolling) action = stale(ms) ? Abort : Finish;
            state = Idle;
            return action;
        }
        if (!p || n > nxgoodix::kContacts) return Abort;
        if (state == Native) return Direct;
        if (n > 2) return state == Scrolling ? Abort : native();
        if (state == Idle) {
            began = last = ms;
            movingEarly = false;
            drift = lateralLimit;
            anchor = p[0];
            state = Single;
        }
        // Only convert a gesture beginning with two contacts. Leave an
        // existing drag, long press, pinch or switched finger set alone.
        if (stale(ms)) return state == Scrolling ? Abort : native();
        last = ms;
        // Let slow strokes finish crossing the threshold if *both* fingers
        // already moved together within the original window. Do not turn a
        // stationary hold or a slow second finger into an unexpected drag.
        if (state != Scrolling && ms - began > (movingEarly ? 450u : 220u)) return native();
        if (n == 1) {
            if (state == Scrolling) {
                state = Idle;
                const bool first = p->id == anchor.id;
                if (!first && p->id != other.id) return Abort;
                const Point &prev = first ? lastAnchor : lastOther;
                if (mag(lateral(*p, first ? anchor : other, landscape)) > drift ||
                    mag(lateral(*p, prev, landscape)) > lateralLimit ||
                    distance(*p, prev) > maxStep) return Abort;
                return Finish;
            }
            return state == Single && p->id == anchor.id && distance(*p, anchor) <= 12 * 16
                ? Direct : native();
        }
        const unsigned i = p[0].id == anchor.id ? 0 : 1;
        const Point &a = p[i], &b = p[1-i];
        if (a.id != anchor.id || b.id == a.id || (state != Single && b.id != other.id))
            return state == Scrolling ? Abort : native();
        if (state == Single) {
            if (distance(a, anchor) > 12 * 16 || distance(a, b) < 64 * 16 ||
                distance(a, b) > 1024 * 16) return native();
            anchor = current = a;
            other = b;
            state = Pair;
            return Direct;
        }
        // GT9916R units are 1/16 physical pixel. In landscape the sensor
        // X axis is vertical. Router performs the rotation exactly once.
        const int va = landscape ? a.x - anchor.x : a.y - anchor.y;
        const int vb = landscape ? b.x - other.x : b.y - other.y;
        const int ha = lateral(a, anchor, landscape), hb = lateral(b, other, landscape);
        const int vertical = mag(va) < mag(vb) ? mag(va) : mag(vb);
        const int horizontal = mag(ha) > mag(hb) ? mag(ha) : mag(hb);
        // A long swipe often drifts a little on the narrow screen. Allow
        // common drift up to a quarter of the vertical travel, capped at 96
        // pixels. Still reject sudden turns, diverging fingers and jumps.
        if (state == Scrolling && vertical / 4 > drift)
            drift = vertical / 4 > 96 * 16 ? 96 * 16 : vertical / 4;
        // Leave crosswise motion and pinch native until conversion. After
        // conversion a turn or diverging pair cancels instead of dropping.
        if (horizontal > drift || mag(ha-hb) > 16 * 16 || mag(va-vb) > 24 * 16)
            return state == Scrolling ? Abort : native();
        if (state == Scrolling) {
            if (mag(lateral(a, lastAnchor, landscape)) > lateralLimit ||
                mag(lateral(b, lastOther, landscape)) > lateralLimit ||
                distance(a, lastAnchor) > maxStep || distance(b, lastOther) > maxStep) return Abort;
            track(a, b, landscape);
            return Move;
        }
        if (mag(va) > maxStep || mag(vb) > maxStep) return native();
        if ((va < 0) != (vb < 0) || vertical < 2 * horizontal) return Direct;
        if (vertical >= 12 * 16) movingEarly = true;
        if (vertical < 32 * 16) return Direct;
        state = Scrolling;
        track(a, b, landscape);
        return Begin;
    }
};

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
