// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/NxScreenReport.h"
#include <cassert>
#include <cstring>

// Decode the short HID items and check each logical collection, including
// inherited report counts and physical units at the start of a new finger.
static void checkDescriptor() {
    const auto &d = nxscreen::descriptor;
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
                if (bits % 48 == 16) assert(usage == 0x30 && physical == 710);
                else assert(usage == 0x31 && physical == 1570);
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
}

static void slot(const uint8_t *out, unsigned id, unsigned flags, unsigned x = 0, unsigned y = 0) {
    const auto *p = out + 1 + 6 * id;
    assert(out[0] == 1 && p[0] == flags && p[1] == (flags ? id + 1 : 0));
    assert(nxgoodix::le16(p + 2) == x && nxgoodix::le16(p + 4) == y);
}

int main() {
    checkDescriptor();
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
