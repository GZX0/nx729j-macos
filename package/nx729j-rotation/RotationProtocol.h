// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "../GopFramebuffer/NativeGOPWire.h"

namespace nx_rotation {
constexpr uint32_t kABI = 0x4e585201; // NXR 1. Both IOServiceOpen type and mode version.
constexpr uint32_t kBegin = 4;
constexpr uint64_t kMaxBytes = 192ull * 1024 * 1024;

inline bool modeOK(const NGPMode &mode) {
    return mode.version == kABI && mode.format == NGP_BGRX8888 &&
           mode.width == 1116 && mode.height == 2480 &&
           mode.stride >= 1116 * 4 && mode.stride <= 65536 && !(mode.stride & 3) &&
           mode.bytes == mode.height * mode.stride;
}

inline bool frameOK(const NGPSwap &s) {
    bool half = s.format == NGP_RGBA16F_LINEAR || s.format == NGP_RGBA16F_ENCODED;
    unsigned bpp = half ? 8u : 4u;
    return s.sequence && s.reserved && (half || s.format == NGP_BGRX8888) &&
           s.width == 2480 && s.height == 1116 &&
           s.stride >= s.width * bpp && s.stride <= 65536 && !(s.stride & (bpp - 1)) &&
           s.bytes >= s.stride * s.height && s.bytes <= kMaxBytes;
}

// An IO mapping can report the byte length rather than the last complete
// page. Never increase it without first proving the extent of its VM region.
inline uint64_t importLength(uint64_t base, uint64_t size, uint64_t reported,
                             uint64_t region, uint64_t extent, uint64_t page) {
    if ((page != 16384 && page != 4096) || !base || (base & (page - 1)) ||
        !size || size > kMaxBytes || reported < size || base < region ||
        region > UINT64_MAX - extent || base - region >= extent) return 0;
    const uint64_t rounded = (size + page - 1) & ~(page - 1);
    if (rounded > extent - (base - region) || reported > rounded) return 0;
    return rounded;
}

// One wait result, one matching terminal report. No further writes after a
// lost lease, a transport failure, or a command which did not retire.
template<class Transport> struct Lease {
    Transport &transport;
    uint64_t sequence;
    bool called = false, granted = false, terminal = false;

    static bool take(void *arg) {
        auto &self = *static_cast<Lease *>(arg);
        if (!self.sequence || self.called || self.terminal) return false;
        self.called = true;
        self.granted = self.transport.begin(self.sequence);
        return self.granted;
    }

    bool finish(uint32_t status) {
        if (terminal || !sequence || (!status && !granted)) return false;
        terminal = true;
        // A failed begin may mean the kernel already recovered the frame.
        // Closing our exclusive connection resolves an ambiguous IPC error.
        if (called && !granted) return false;
        return transport.complete(NGPComplete{sequence, status, 0}) && !status;
    }
};
} // namespace nx_rotation
