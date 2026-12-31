// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J HyperOS4 DTBO 14 fragment 61: nubia,usb_switch_dp. TLMM
// GPIO11 is the orientation input in the same machine's Linux DTS.
// No direction changes, FSA4480 transactions, VBUS, PHY or DP programming.
#pragma once
#include <stdint.h>
#include "NxDpRoute.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <stdio.h>
#include <errno.h>
#endif

namespace nx_dp_switch {
constexpr unsigned pins[] = {11, 90, 91};

template<class Window, class Busy>
int snapshot(char *out, unsigned size, Busy busy) {
    if (!out || size < 2) return -EINVAL;
    out[0] = 0;
    Window io[3];
    unsigned cfg[3] = {}, levels[3] = {};
    const char *bits[3] = {"na", "na", "na"};
    bool partial = false, changed = false;
    for (unsigned i=0; i<3; ++i) {
        if (busy()) return -EBUSY;
        if (!io[i].open(0xf100000ull + 0x1000ull * pins[i])) return -EIO;
    }
    // Reverse the order on the second pass to catch a switch during
    // a cable flip. An unstable snapshot must expose no latched values.
    for (unsigned j=0; j<6; ++j) {
        if (busy()) return -EBUSY;
        const unsigned i = j<3 ? j : 5-j;
        const uint32_t before = io[i].read(0);
        if (before == ~0u) return -EIO;
        if (j>=3 && cfg[i]!=before) { changed=true; break; }
        cfg[i] = before;
        if (gpio(before, i!=0)) {
            const uint32_t raw = io[i].read(4);
            if (raw & ~3u) return -EIO;
            const unsigned level = (raw >> (i!=0)) & 1u;
            if (j>=3 && levels[i]!=level) { changed=true; break; }
            levels[i] = level;
            bits[i] = level ? "1" : "0";
        } else partial = true;
        const uint32_t after = io[i].read(0);
        if (after == ~0u) return -EIO;
        if (after != before) { changed=true; break; }
    }
    if (busy()) return -EBUSY;
    // The live phone has OE clear on both switch pins. Preserve the
    // distinction between a stable pad voltage and an output latch.
    InputPads pads{};
    const bool inputs=!changed && cfg[0]==1 && cfg[1]==1 && cfg[2]==1;
    if (inputs) {
        const auto state=pads.sample([&](unsigned pin,unsigned offset) {
            return io[pin==11 ? 0 : pin-89].read(offset);
        },[&](){return !busy();});
        if (state==InputPads::Busy) return -EBUSY;
        if (state==InputPads::Invalid) return -EIO;
        changed=state!=InputPads::Stable || pads.level(0)!=levels[0];
    }
    const auto aux = decode(gpio(cfg[1],true),levels[1],gpio(cfg[2],true),levels[2]);
    const int n = changed ? snprintf(out, size, "DPSW st=changed applied=0") :
        inputs ? snprintf(out,size,"DPSW st=partial cfg11=%08x cfg90=%08x cfg91=%08x "
                 "in11=%s en_latch=na mode_latch=na aux_latch=unknown pad90=%u pad91=%u applied=0",
                 cfg[0],cfg[1],cfg[2],bits[0],pads.level(1),pads.level(2)) :
        snprintf(out, size, "DPSW st=%s cfg11=%08x cfg90=%08x cfg91=%08x "
                 "in11=%s en_latch=%s mode_latch=%s aux_latch=%s applied=0",
                 partial ? "partial" : "stable", cfg[0], cfg[1], cfg[2], bits[0], bits[1], bits[2],name(aux));
    if (n<=0 || unsigned(n)>=size) { out[0]=0; return -EOVERFLOW; }
    return n;
}
} // namespace nx_dp_switch
