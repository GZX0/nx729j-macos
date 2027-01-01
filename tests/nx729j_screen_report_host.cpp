// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/NxScreenReport.h"
#include <cassert>
#include <cstring>

struct DescriptorBuffer {
    uint8_t data[nxscreen::descriptorBytes] = {};
    size_t length = sizeof data;
    size_t writeBytes(size_t offset, const void *src, size_t size) {
        if (offset > length || size > length - offset) return 0;
        std::memcpy(data + offset, src, size);
        return size;
    }
};

// Decode the short HID items and check each logical collection, including
// inherited report counts and physical units at the start of a new finger.
static void checkDescriptor(bool landscape) {
    DescriptorBuffer buffer;
    assert(nxscreen::writeDescriptor(buffer, landscape));
    const auto &d = buffer.data;
    unsigned page = 0, usage = 0, size = 0, count = 0, maximum = 0, physical = 0;
    unsigned exponent = 0, unit = 0, depth = 0, fingers = 0, bits = 0, ids = 0;
    for (unsigned i = 0; i < sizeof d;) {
        const unsigned tag = d[i++], width = tag & 3;
        assert(width < 3 && i + width <= sizeof d);
        unsigned v = 0;
        for (unsigned j = 0; j < width; ++j) v |= unsigned(d[i++]) << (j * 8);
        switch (tag & 0xfc) {
        case 0x04: page = v; break;
        case 0x08: usage = (usage << 8) | v; break;
        case 0x14: case 0x34: assert(v == 0); break;
        case 0x24: maximum = v; break;
        case 0x44: physical = v; break;
        case 0x54: exponent = v; break;
        case 0x64: unit = v; break;
        case 0x74: size = v; break;
        case 0x84: assert(v == 1 && !ids); ++ids; break;
        case 0x94: count = v; break;
        case 0xa0:
            assert(page == 13);
            if (!depth) assert(v == 1 && usage == 4);
            else { assert(depth == 1 && v == 2 && usage == 0x22); ++fingers; }
            ++depth;
            usage = 0;
            break;
        case 0xc0:
            assert(depth && bits == fingers * 48);
            --depth;
            break;
        case 0x80:
            assert(depth == 2 && ids == 1);
            switch (bits % 48) {
            case 0:
                assert(page == 13 && usage == 0x42324734 && v == 2 && size == 1 && count == 4);
                assert(maximum == 1 && !physical && !unit && !exponent);
                break;
            case 4: assert(!usage && v == 3 && size * count == 4); break;
            case 8: assert(page == 13 && usage == 0x51 && v == 2 && size == 8 && count == 1 && maximum >= 10); break;
            case 16: case 32:
                assert(page == 1 && v == 2 && size == 16 && count == 1 && maximum == 32767);
                assert(unit == 0x11 && exponent == 0x0e);
                if (bits % 48 == 16) assert(usage == 0x30 && physical == (landscape ? 1570 : 710));
                else assert(usage == 0x31 && physical == (landscape ? 710 : 1570));
                break;
            default: assert(false);
            }
            bits += count * size;
            usage = 0;
            break;
        default: assert(false);
        }
    }
    assert(!depth && fingers == 10 && bits + 8 == nxscreen::bytes * 8);
    for (size_t n = 0; n < sizeof d; ++n) {
        buffer.length = n;
        assert(!nxscreen::writeDescriptor(buffer, landscape));
    }
}

static void slot(const uint8_t *out, unsigned id, unsigned flags, unsigned x = 0, unsigned y = 0) {
    const auto *p = out + 1 + 6 * id;
    assert(out[0] == 1 && p[0] == flags && p[1] == (flags ? id + 1 : 0));
    assert(nxgoodix::le16(p + 2) == x && nxgoodix::le16(p + 4) == y);
}

static void checkLandscape() {
    nxscreen::Router r;
    uint8_t out[nxscreen::bytes];
    const nxgoodix::Point p[] = {{0,0,0}, {17855,0,1}, {17856,39680,2}, {0,39679,3}, {3200,30240,9}};
    assert(r.update(p, 5, out, true));
    slot(out, 0, 7, 0, 32767);
    slot(out, 1, 7, 0, 0);
    slot(out, 2, 7, 32767, 0);
    slot(out, 3, 7, 32767, 32767);
    for (unsigned i = 4; i < 9; ++i) slot(out, i, 0);
    constexpr unsigned x = 30240u * 32767 / 39679, y = 32767 - 3200u * 32767 / 17855;
    slot(out, 9, 7, x, y);
    assert(r.update(p + 4, 1, out, true));
    slot(out, 0, 4, 0, 32767);
    slot(out, 9, 7, x, y);
    assert(r.cancel(out));
    slot(out, 0, 0);
    slot(out, 9, 15, x, y);
    assert(r.update(nullptr, 0, out, true) && !r.active());
    slot(out, 9, 4, x, y);
    nxgoodix::Point ten[10] = {};
    for (unsigned i = 0; i < 10; ++i) ten[i] = {3200, 30240, uint8_t(9 - i)};
    assert(r.update(ten, 10, out, true));
    for (unsigned i = 0; i < 10; ++i) slot(out, i, 7, x, y);
}

static void checkWirePan() {
    // Berlin-D packet fixtures. Interleaved IDs and little-endian raw
    // 1/16-pixel coordinates go through the real decoder and pan filter.
    const uint8_t header[] = {0x80,0,2,0,0,0,0x82,0};
    unsigned count = 0;
    assert(nxgoodix::header(header,sizeof header,&count) && count == 2);
    uint8_t payload[] = {0x70,0,0x00,0x20,0,0x30,0,0,
                         0x20,0,0x00,0x20,0,0x40,0,0, 0x40,1};
    nxgoodix::Point points[2];
    assert(nxgoodix::points(payload,sizeof payload,count,points));
    using Pan = nxscreen::VerticalPan;
    Pan pan;
    assert(pan.step(points,count,true,100) == Pan::Direct);
    // Successive scans exchange their physical order. X rising 48 pixels
    // means the contacts move up on the rotated screen.
    uint8_t move[] = {0x20,0,0,0x23,0,0x40,0,0,
                      0x70,0,0,0x23,0,0x30,0,0, 0x46,1};
    assert(nxgoodix::points(move,sizeof move,count,points));
    assert(pan.step(points,count,true,110) == Pan::Begin);
    assert(pan.anchor.id == 7 && pan.current.id == 7);
    nxscreen::Router r;
    uint8_t out[nxscreen::bytes] = {};
    const unsigned x = 0x3000u * 32767 / 39679;
    assert(r.update(&pan.anchor,1,out,true));
    slot(out,7,7,x,32767 - 0x2000u * 32767 / 17855);
    assert(r.update(&pan.current,1,out,true));
    slot(out,7,7,x,32767 - 0x2300u * 32767 / 17855);
    slot(out,2,0);
    assert(pan.step(points,count,true,109) == Pan::Abort); // time regression
    move[2] ^= 1;
    assert(!nxgoodix::points(move,sizeof move,count,points));
}

static void checkSlowPan() {
    using Pan = nxscreen::VerticalPan;
    for (int direction = -1; direction <= 1; direction += 2) {
        for (unsigned landscape = 0; landscape < 2; ++landscape) {
            Pan pan;
            auto sample = [&](unsigned ms, int vertical, int drift = 0) {
                const uint16_t x = uint16_t(8000 + 16*drift);
                const uint16_t y = uint16_t(9000 + 16*vertical*direction);
                const uint16_t x2 = uint16_t(x+3200);
                nxgoodix::Point p[2] = {
                    {landscape ? y : x, landscape ? x : y, 7},
                    {landscape ? y : x2, landscape ? x2 : y, 4}
                };
                return pan.step(p,2,landscape,ms);
            };
            // A held pair should not start scrolling when it moves late.
            assert(sample(0,0)==Pan::Direct && sample(110,0)==Pan::Direct);
            assert(sample(220,11)==Pan::Direct && sample(221,33)==Pan::Direct);
            assert(!pan.scrolling() && pan.step(nullptr,0,landscape,230)==Pan::Direct);
            // Exact limits on admission. A previous early-moving pair
            // must never extend a later stationary pair's time window.
            for (unsigned t=450; t<=451; ++t) {
                assert(sample(0,0)==Pan::Direct && sample(110,0)==Pan::Direct);
                assert(sample(220,12)==Pan::Direct && sample(340,31)==Pan::Direct);
                assert(sample(t,32)==(t==450 ? Pan::Begin : Pan::Direct));
                assert(pan.step(nullptr,0,landscape,t+1)==(t==450 ? Pan::Finish : Pan::Direct));
            }
            assert(sample(0,0)==Pan::Direct && sample(100,0)==Pan::Direct);
            assert(sample(210,0)==Pan::Direct && sample(230,40)==Pan::Direct);
            assert(pan.step(nullptr,0,landscape,240)==Pan::Direct);
            // A diagonal cannot start a vertical drag. Once underway,
            // common drift is tolerated only within a bounded envelope.
            assert(sample(0,0)==Pan::Direct && sample(30,32,17)==Pan::Direct);
            assert(sample(60,48,18)==Pan::Begin);
            assert(sample(90,160,38)==Pan::Move && sample(120,250,60)==Pan::Move);
            assert(sample(150,350,84)==Pan::Move && sample(180,410,96)==Pan::Move);
            assert(sample(210,430,97)==Pan::Abort);
        }
    }
}
int main() {
    checkDescriptor(false);
    checkDescriptor(true);
    checkLandscape();
    checkWirePan();
    checkSlowPan();
    nxscreen::Router r;
    uint8_t storage[nxscreen::bytes + 2];
    std::memset(storage, 0xa5, sizeof storage);
    uint8_t *out = storage + 1;
    assert(!r.active() && !r.update(nullptr, 0, out) && !r.cancel(out));
    nxgoodix::Point p[] = {{17856, 39680, 9}, {0, 0, 0}};
    assert(r.update(p, 2, out) && r.active());
    slot(out, 0, 7);
    slot(out, 9, 7, 32767, 32767);
    for (unsigned i = 1; i < 9; ++i) slot(out, i, 0);
    p[0] = {0, 39679, 0};
    p[1] = {17855, 0, 9};
    assert(r.update(p, 2, out));
    slot(out, 0, 7, 0, 32767);
    slot(out, 9, 7, 32767, 0);
    // One finger lifts while another appears, with no renumbering.
    p[0] = {8927, 19839, 4};
    assert(r.update(p, 2, out));
    slot(out, 0, 4, 0, 32767);
    slot(out, 4, 7, 8927u * 32767 / 17855, 19839u * 32767 / 39679);
    slot(out, 9, 7, 32767, 0);
    assert(r.cancel(out) && r.active());
    slot(out, 0, 0);
    slot(out, 4, 15, 8927u * 32767 / 17855, 19839u * 32767 / 39679);
    slot(out, 9, 15, 32767, 0);
    assert(r.update(nullptr, 0, out) && !r.active());
    slot(out, 4, 4, 8927u * 32767 / 17855, 19839u * 32767 / 39679);
    slot(out, 9, 4, 32767, 0);
    assert(!r.cancel(out) && !r.update(p, 0, out));

    nxgoodix::Point ten[10] = {};
    for (unsigned i = 0; i < 10; ++i) ten[i] = {17855, 39679, uint8_t(9 - i)};
    assert(r.update(ten, 10, out));
    for (unsigned i = 0; i < 10; ++i) slot(out, i, 7, 32767, 32767);
    assert(!r.update(nullptr, 1, out) && !r.update(ten, 11, out));
    assert(!r.update(nullptr, 0, nullptr) && !r.cancel(nullptr));
    ten[0] = {0, 0, 8};
    assert(!r.update(ten, 10, out));
    ten[0].id = 255;
    assert(!r.update(ten, 10, out) && r.active());
    assert(r.update(nullptr, 0, out) && !r.active());
    for (unsigned i = 0; i < 10; ++i) slot(out, i, 4, 32767, 32767);
    assert(storage[0] == 0xa5 && storage[sizeof storage - 1] == 0xa5);
}
