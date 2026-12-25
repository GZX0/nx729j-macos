// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J GT9916R, Berlin D wire formats only. No I/O, firmware update or reset.
// References: Linux v6.18 drivers/input/touchscreen/goodix_berlin{,_spi,_core}
// and NikkaGames/GT9916R_Windows_NX729J driver/vhidmini.{h,c}. The PID and
// coordinate limits match the NX729J A17 firmware and goodix-berlin@0 DT.
#ifndef NX729J_GOODIX_H
#define NX729J_GOODIX_H
#include <stddef.h>
#include <stdint.h>

namespace nxgoodix {
constexpr uint32_t kVersion = 0x10014;
constexpr uint32_t kInfo = 0x10070;
// Only the event mailbox documented for this phone. Never fall back to it
// if the controller itself reports a different address.
constexpr uint32_t kEvent = 0x10308;
constexpr unsigned kContacts = 10;
struct Point { uint16_t x, y; uint8_t id; };

// All functions return true on success. On failure outputs are untouched.
// Pass exact wire lengths, excluding the SPI read prefix. Read the version
// first, then IC_INFO. Use only the address returned by a successful info().
static inline uint16_t le16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (uint16_t(p[1]) << 8));
}
static inline uint32_t le32(const uint8_t *p) {
    return le16(p) | (uint32_t(le16(p + 2)) << 16);
}
static inline bool checksum(const uint8_t *data, size_t n) {
    if (!data || n < 3 || n > 1024) return false;
    uint32_t sum = 0;
    for (size_t i = 0; i < n - 2; ++i) sum += data[i];
    return static_cast<uint16_t>(sum) == le16(data + n - 2);
}
static inline bool version(const uint8_t *data, size_t n) {
    if (n != 28 || !checksum(data, n)) return false;
    // Patch PID at byte 10. The A17 image stores the same eight bytes at
    // file offset 17. Do not require one particular patch revision or sensor.
    constexpr uint8_t pid[] = {'9','9','1','6','R',0,0,0};
    for (size_t i = 0; i < sizeof(pid); ++i)
        if (data[10 + i] != pid[i]) return false;
    return !(data[0] == 'N' && data[1] == 'O' && data[2] == 'C' &&
             data[3] == 'O' && data[4] == 'D' && data[5] == 'E');
}

static inline bool info(const uint8_t *data, size_t n, uint32_t *address) {
    // length, version, features, channel counts, five variable lists,
    // packed Berlin-D misc block, optional extension, checksum.
    constexpr size_t fixed = 2 + 16 + 10 + 4, miscBytes = 114;
    constexpr unsigned limits[] = {8, 20, 20, 20, 8};
    if (!address || n < fixed + 5 + miscBytes + 2 || n > 1024 ||
        !checksum(data, n) || le16(data) != n || n > kEvent - kInfo) return false;
    size_t offset = fixed;
    for (unsigned limit : limits) {
        if (offset >= n - 2) return false;
        unsigned count = data[offset++];
        if (count > limit) return false;
        offset += 2 * count;
    }
    if (offset + miscBytes > n - 2) return false;
    const uint8_t *misc = data + offset;
    uint32_t event = le32(misc + 44);
    if (event != kEvent || le16(misc + 48) != 8 || le16(misc + 50) != 8)
        return false;
    // The command mailbox must fit entirely between IC_INFO and the event.
    // Use subtraction so a bogus address cannot wrap into the allowed region.
    uint32_t cmd = le32(misc);
    unsigned cmdBytes = le16(misc + 4);
    if (cmd < kInfo + n || cmd >= event || cmdBytes < 4 || cmdBytes > event - cmd)
        return false;
    // Reply, state, firmware upload and raw frame header are separate buffers.
    constexpr uint32_t eventEnd = kEvent + 8 + kContacts * 8 + 2;
    for (unsigned i = 6; i <= 24; i += 6) {
        uint32_t begin = le32(misc + i);
        unsigned len = le16(misc + i + 4);
        if (len && (!begin || len > UINT32_MAX - begin ||
                    (begin < eventEnd && begin + len > event))) return false;
    }
    *address = event;
    return true;
}

// True only for a touch frame. A valid count of zero releases all fingers.
static inline bool header(const uint8_t *data, size_t n, unsigned *count) {
    if (!count || n != 8 || !checksum(data, n) || !(data[0] & 0x80)) return false;
    unsigned touches = data[2] & 15;
    if (touches > kContacts) return false;
    *count = touches;
    return true;
}

// Pass count * 8 + 2 bytes at event + 8, and storage for count points.
// A release has no payload. Coordinates are raw, in sixteenths of a pixel.
static inline bool points(const uint8_t *data, size_t n, unsigned count, Point *out) {
    if (!count) return n == 0;
    if (!out || count > kContacts || n != count * 8 + 2 || !checksum(data, n)) return false;
    unsigned ids = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *p = data + i * 8;
        unsigned id = p[0] >> 4, type = p[0] & 15;
        if (id >= kContacts || (ids & (1u << id)) || type == 1 || type == 3 ||
            le16(p + 2) > 0x45c0 || le16(p + 4) > 0x9b00) return false;
        ids |= 1u << id;
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *p = data + i * 8;
        out[i] = {le16(p + 2), le16(p + 4), static_cast<uint8_t>(p[0] >> 4)};
    }
    return true;
}

// Caller supplies 8 bytes. Clock the whole read under one CS assertion,
// with three 0xff dummy bytes, and discard the first 8 received bytes.
static inline bool readPrefix(uint8_t *out, uint32_t address) {
    if (!out || (address != kVersion && address != kInfo &&
                 address != kEvent && address != kEvent + 8)) return false;
    out[0] = 0xf1;
    for (unsigned i = 0; i < 4; ++i) out[1 + i] = uint8_t(address >> (24 - i * 8));
    out[5] = out[6] = out[7] = 0xff;
    return true;
}

// Caller supplies 6 bytes. Emit only the event-clear packet, never a command.
static inline bool ack(uint8_t *out, uint32_t address) {
    if (!out || address != kEvent) return false;
    out[0] = 0xf0;
    for (unsigned i = 0; i < 4; ++i) out[1 + i] = uint8_t(address >> (24 - i * 8));
    out[5] = 0;
    return true;
}
} // namespace nxgoodix
#endif
