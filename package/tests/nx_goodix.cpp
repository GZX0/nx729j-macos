// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic packets only. No firmware, controller or kernel headers required.
#include "../NxGoodix.h"
using namespace nxgoodix;

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

static void put16(uint8_t *p, unsigned v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    put16(p, v);
    put16(p + 2, v >> 16);
}
static void seal(uint8_t *p, size_t n) {
    unsigned sum = 0;
    for (size_t i = 0; i < n - 2; ++i) sum += p[i];
    put16(p + n - 2, sum);
}

int main() {
    uint8_t packet[9] = {};
    packet[8] = 0xaa;
    CHECK(readPrefix(packet, kVersion));
    const uint8_t expected[] = {0xf1,0,1,0,0x14,0xff,0xff,0xff,0xaa};
    for (unsigned i = 0; i < sizeof(packet); ++i) CHECK(packet[i] == expected[i]);
    CHECK(readPrefix(packet, kInfo) && packet[4] == 0x70);
    CHECK(readPrefix(packet, kEvent) && packet[3] == 3 && packet[4] == 8);
    CHECK(readPrefix(packet, kEvent + 8) && packet[4] == 0x10);
    CHECK(!readPrefix(nullptr, kVersion) && !ack(nullptr, kEvent));
    CHECK(!ack(packet, kVersion) && !ack(packet, kInfo) && !ack(packet, kEvent + 8));
    const uint32_t unknown[] = {0, 0x10000, 0x1000c, 0x10068, 0x10180, 0x10307,
                                0x10309, 0x10380, 0x12400, 0xfffffff0};
    for (uint32_t addr : unknown) CHECK(!readPrefix(packet, addr) && !ack(packet, addr));
    CHECK(packet[0] == 0xf1 && packet[4] == 0x10 && packet[5] == 0xff);
    CHECK(ack(packet, kEvent));
    const uint8_t clear[] = {0xf0,0,1,3,8,0,0xff,0xff,0xaa};
    for (unsigned i = 0; i < sizeof(packet); ++i) CHECK(packet[i] == clear[i]);

    uint8_t v[28] = {'B','E','R','L','I','N',2,0,4,0,'9','9','1','6','R',
                     0,0,0,7,0x80,2,0x42,0,0xff};
    seal(v, sizeof(v));
    CHECK(version(v, 28) && !version(nullptr, 28));
    for (size_t n = 0; n < 28; ++n) CHECK(!version(v, n));
    v[16] = 1;
    seal(v, 28);
    CHECK(!version(v, 28));
    v[16] = 0;
    seal(v, 28);
    v[18] ^= 1;
    CHECK(!version(v, 28));

    // Deliberately unaligned. Lists at offset 32 have 1,2,0,3,1 elements.
    uint8_t raw[168] = {};
    uint8_t *ic = raw + 1;
    constexpr size_t size = 167; // 32 + 5 + 14 + 114 + 2
    put16(ic, size);
    ic[32] = 1; ic[35] = 2; ic[40] = 0; ic[41] = 3; ic[48] = 1;
    uint8_t *misc = ic + 51;
    put32(misc, 0x10180);
    put16(misc + 4, 16);
    put32(misc + 18, 0x12410);
    put16(misc + 22, 4096);
    put32(misc + 44, 0x10308);
    put16(misc + 48, 8);
    put16(misc + 50, 8);
    seal(ic, size);
    uint32_t address = 0;
    CHECK(info(ic, size, &address) && address == 0x10308);
    CHECK(!info(ic, size, nullptr) && !info(nullptr, size, &address));
    address = 0xdead;
    for (size_t n = 0; n < size; ++n) CHECK(!info(ic, n, &address));
    CHECK(!info(ic, 1025, &address));
    ic[4] ^= 1;
    CHECK(!info(ic, size, &address));
    ic[4] ^= 1;
    struct Mutation { unsigned offset, value; };
    const Mutation invalid[] = {
        {0, size - 1}, {32, 9}, {35, 21}, {40, 21}, {41, 21}, {48, 9}, {48, 2},
        {51, 0x10070}, {51, 0x10304}, {51, 0xffffffff}, {55, 0}, {55, 0xffff},
        {69, 0x10309}, {69, 0xfffffffe}, {95, 0}, {95, 0x10180}, {95, 0x10309},
        {95, 0x10070}, {95, 0xfffffff0}, {99, 9}, {101, 16}
    };
    for (auto change : invalid) {
        uint32_t saved = le32(ic + change.offset);
        put32(ic + change.offset, change.value);
        seal(ic, size);
        CHECK(!info(ic, size, &address) && address == 0xdead);
        put32(ic + change.offset, saved);
    }
    seal(ic, size);
    CHECK(info(ic, size, &address));

    uint8_t frame[8] = {0x80, 0xff, 0x92, 0, 0, 0, 0x11, 0x02};
    unsigned count = 99;
    CHECK(header(frame, 8, &count) && count == 2);
    CHECK(!header(frame, 7, &count) && !header(frame, 8, nullptr));
    frame[0] = 0x40;
    seal(frame, 8);
    CHECK(!header(frame, 8, &count));
    frame[0] = 0x80; frame[2] = 11;
    seal(frame, 8);
    CHECK(!header(frame, 8, &count) && count == 2);
    frame[2] = 0;
    CHECK(!header(frame, 8, &count));
    seal(frame, 8);
    CHECK(header(frame, 8, &count) && count == 0);
    CHECK(points(nullptr, 0, 0, nullptr));

    Point out[10] = {};
    uint8_t contacts[82] = {};
    for (unsigned i = 0; i < 10; ++i) {
        uint8_t *p = contacts + 8 * i;
        p[0] = uint8_t(i << 4);
        put16(p + 2, 0x45c0 - i);
        put16(p + 4, 0x9b00 - i);
        seal(contacts, 8 * (i + 1) + 2);
        CHECK(points(contacts, 8 * (i + 1) + 2, i + 1, out));
        CHECK(out[i].id == i && out[i].x == 0x45c0 - i && out[i].y == 0x9b00 - i);
        // The checksum bytes will become the next point's status and padding.
    }
    for (unsigned n = 0; n < 82; ++n) CHECK(!points(contacts, n, 10, out));
    CHECK(!points(contacts, 82, 10, nullptr) && !points(nullptr, 82, 10, out));
    CHECK(!points(contacts, 82, 11, out) && !points(contacts, 2, 0, out));
    contacts[80] ^= 1;
    CHECK(!points(contacts, 82, 10, out));
    out[0].x = 4;
    const uint8_t invalidStatus[] = {0x80,0xa0,0x91,0x93};
    for (uint8_t status : invalidStatus) {
        contacts[72] = status;
        seal(contacts, 82);
        CHECK(!points(contacts, 82, 10, out) && out[0].x == 4);
    }
    contacts[72] = 0x90;
    put16(contacts + 74, 0x45c1);
    seal(contacts, 82);
    CHECK(!points(contacts, 82, 10, out));
    put16(contacts + 74, 0);
    put16(contacts + 76, 0x9b01);
    seal(contacts, 82);
    CHECK(!points(contacts, 82, 10, out));
    return 0;
}
