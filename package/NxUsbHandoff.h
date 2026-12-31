// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J inherited DWC3 state. Observation only, never a grant to use DMA,
// change clocks, reset the core or assume ownership of the PHY supplies.
#pragma once
#include <stdint.h>

namespace nx_usb {
struct Report {
    int32_t state;
    uint32_t off, reset, pipe, ref, id, ctl, hw, dev, status, cap;
};
enum : int32_t {
    ReadFailed = -1, ClocksUnavailable = -2, Unstable = -3, UnknownCore = -4,
    WrongMode = -5, Active = 1, Halted = 2
};

namespace detail {
// Preserve the first clock blocker on the original pass. The last read
// often points at a healthy PIPE mux even when the domain is off.
struct ClockFault {
    uint64_t pa=0;
    uint32_t value=0;
    void note(uint64_t address,uint32_t word) {
        if (!pa) { pa=address; value=word; }
    }
};
// GCC offsets from gcc-sm8550.c and the pinned QcomDwc3. The first five
// CLK_OFF bits use the same order as NxWcnSnapshot.h. Bits 5..7 are PHY
// AUX, PHY COM AUX and PIPE. Bits 9:8 and 11:10 retain the two CFG_GDSCR
// completion fields (USB30 and PHY). Only 2 means fully powered up.
template<class Read>
inline int32_t clocks(Read &read, Report &r, ClockFault *fault=nullptr) {
    constexpr uint64_t gcc = 0x100000;
    constexpr uint32_t branches[] = {0x39018, 0x39088, 0x3908c, 0x39028, 0x39024,
                                     0x39060, 0x39064, 0x39068};
    constexpr uint32_t resets[] = {0x39000, 0x12000, 0x50000, 0x50008};
    uint32_t usb = 0, phy = 0, word = 0;
    if (!read(gcc + 0x39008, usb) || !read(gcc + 0x5001c, phy)) return ReadFailed;
    r.off = ((usb >> 15) & 3u) << 8 | ((phy >> 15) & 3u) << 10;
    if (fault && (r.off&0x300)!=0x200) fault->note(gcc+0x39008,usb);
    if (fault && (r.off&0xc00)!=0x800) fault->note(gcc+0x5001c,phy);
    for (unsigned i = 0; i < 4; ++i) {
        if (!read(gcc + resets[i], word)) return ReadFailed;
        r.reset |= (word & 1u) << i;
        if (fault && (word&1)) fault->note(gcc+resets[i],word);
    }
    for (unsigned i = 0; i < 8; ++i) {
        if (!read(gcc + branches[i], word)) return ReadFailed;
        r.off |= (word >> 31) << i;
        if (i >= 5) r.pipe |= (word & 1u) << (i - 5);
        if (fault && ((word>>31) || (i>=5 && !(word&1)))) fault->note(gcc+branches[i],word);
    }
    if (!read(gcc + 0x3906c, word)) return ReadFailed;
    r.pipe |= (word & 3u) << 8; // [9:8] PIPE mux, [2:0] PHY branch enables
    if (fault && (word&3)) fault->note(gcc+0x3906c,word);
    if (r.off != 0xa00 || r.reset || r.pipe != 7) return ClocksUnavailable;
    if (!read(0x1fd5108, word)) return ReadFailed;
    if (fault && (!(word&1) || word==UINT32_MAX)) fault->note(0x1fd5108,word);
    if (word == UINT32_MAX) return ClocksUnavailable;
    r.ref = word & 1u;
    if (!read(0x1fd5118, word)) return ReadFailed;
    if (fault && (!(word&1) || word==UINT32_MAX)) fault->note(0x1fd5118,word);
    r.ref |= (word & 1u) << 1;
    if (word == UINT32_MAX || r.ref != 3) return ClocksUnavailable;
    return 0;
}

template<class Read>
inline int32_t core(Read &read, Report &r) {
    constexpr uint64_t base = 0x0a60c000;
    if (!read(base + 0x120, r.id)) return ReadFailed; // GSNPSID
    const uint32_t rev = r.id >> 16;
    if (rev != 0x5533 && rev != 0x3331 && rev != 0x3332) return UnknownCore;
    if (!read(base + 0x110, r.ctl) || !read(base + 0x140, r.hw)) return ReadFailed;
    // No device register accesses while in host/OTG mode or core reset.
    if (!r.hw || r.hw == UINT32_MAX || (r.hw & 1u) ||
        ((r.ctl >> 12) & 3u) != 2 || (r.ctl & (1u << 11))) return WrongMode;
    // GHWPARAMS3 describes hardware endpoint counts. It does not guarantee
    // enough FIFO space or the presence of a USB function on this OS.
    if (!read(base + 0x14c, r.cap)) return ReadFailed;
    if (!r.cap || r.cap == UINT32_MAX) return UnknownCore;
    if (!read(base + 0x704, r.dev)) return ReadFailed; // DCTL
    if (r.dev & (1u << 30)) return WrongMode;         // CSFTRST
    if (!read(base + 0x70c, r.status)) return ReadFailed; // DSTS
    if (r.status == UINT32_MAX) return UnknownCore;
    return 0;
}
} // namespace detail

// Require two complete clock checks before touching the controller, then
// recheck around the second sample. No retries after a failed access.
template<class Read>
Report sample(Read read, detail::ClockFault *fault=nullptr) {
    Report r{};
    for (unsigned pass = 0; pass < 4; ++pass) {
        Report next{};
        next.state = detail::clocks(read, next, fault);
        if (next.state) return next;
        if (pass == 0 || pass == 3) continue;
        next.state = detail::core(read, next);
        if (next.state) return next;
        // DSTS includes a moving frame counter. Compare only DEVCTRLHLT.
        if (pass == 2 && (r.id != next.id || r.ctl != next.ctl || r.hw != next.hw ||
                          r.cap != next.cap || r.dev != next.dev || ((r.status ^ next.status) & (1u << 22)))) {
            next.state = Unstable;
            return next;
        }
        r = next;
    }
    r.state = !(r.dev & (1u << 31)) && (r.status & (1u << 22)) ? Halted : Active;
    return r;
}
} // namespace nx_usb
