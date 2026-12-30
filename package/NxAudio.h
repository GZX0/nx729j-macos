// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J: observe the existing TLMM state only. A reset output latch
// does not establish power, codec presence, jack state or playback.
#pragma once
#include "NxWcd.h"
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <stdio.h>
#include <errno.h>
#endif

namespace nx_audio {
struct Pin { unsigned gpio; bool output; };
constexpr Pin pins[] = {
    {wcd::reset, true},              // WCD9385 reset
    {121, true}, {122, false},       // hub I2C4 TFA@34 reset, IRQ
    {123, true}, {124, false}        // hub I2C4 TFA@35 reset, IRQ
};
constexpr unsigned count = sizeof pins / sizeof *pins;

// SM8550 PINGROUP as in NxFanSense.h. Both shared-pad bits must agree:
// non-shared or shared with TLMM selected. Preserve all bits in the log.
constexpr bool readable(unsigned cfg, bool output) {
    constexpr unsigned shared = (1u << 11) | (1u << 12), strongPull = 1u << 13;
    if ((cfg & shared) && (cfg & shared) != shared) return false;
    if ((cfg & strongPull) && (cfg & 3u) != 3u) return false;
    return (cfg & ~(0x1c3u | shared | strongPull)) == (output ? 0x200u : 0u);
}

static bool profile() {
    struct Setting { const char *key; char digit; };
    constexpr Setting required[] = {
        {"buttons",'2'}, {"nx-touch",'2'}, {"nx-panel",'4'}, {"wifi",'5'},
        {"nx-dma",'1'}, {"nx-wcn-power",'1'}, {"native-ufs-root",'1'},
        {"audio",'0'}, {"adsp",'0'}, {"platform-sleep",'0'}, {"cam",'0'}, {"usb",'0'}
    };
    for (const auto &arg : required) {
        char value[3] = {};
        if (!PE_parse_boot_arg_str(arg.key, value, sizeof value) ||
            value[0] != arg.digit || value[1]) return false;
    }
    return true;
}

template<class Window,class Busy>
static int observe(char *text, unsigned size, Busy busy) {
    if (busy()) return -EBUSY;
    Window win[count];
    for (unsigned i = 0; i < count; ++i) {
        if (busy()) return -EBUSY;
        if (!win[i].open(0x0f100000ull + 0x1000ull * pins[i].gpio)) return -EIO;
    }
    unsigned cfg[count] = {}, bit[count] = {};
    const char *level[count] = {};
    bool changed = false, mismatch = false;
    // Bracket the whole set. Do not read the new owner's IO register
    // after a configuration change, even if the new mux is also GPIO.
    for (unsigned pass = 0; pass < 2 && !changed; ++pass) {
        for (unsigned k = 0; k < count; ++k) {
            const unsigned i = pass ? count-1-k : k;
            if (busy()) return -EBUSY;
            const unsigned before = win[i].read(0);
            if (before == ~0u) return -EIO;
            if (pass && cfg[i] != before) { changed = true; break; }
            cfg[i] = before;
            // Allow pull and drive strength only. Never read IO for a
            // different mux, direction or extended GPIO owner.
            if (!readable(before, pins[i].output)) {
                mismatch = true;
                level[i] = "na";
            } else {
                if (busy()) return -EBUSY;
                const unsigned io = win[i].read(4);
                if (io & ~3u) return -EIO;
                const unsigned sample = (io >> (pins[i].output ? 1 : 0)) & 1u;
                if (pass && sample != bit[i]) { changed = true; break; }
                bit[i] = sample;
                level[i] = sample ? "1" : "0";
            }
            if (busy()) return -EBUSY;
            const unsigned after = win[i].read(0);
            if (after == ~0u) return -EIO;
            if (after != before) { changed = true; break; }
        }
    }
    if (busy()) return -EBUSY;
    const int n = changed ? snprintf(text, size, "AUDIO st=changed applied=0") : snprintf(text, size,
        "AUDIO st=%s cfg=%03x/%03x/%03x/%03x/%03x level=%s/%s/%s/%s/%s applied=0",
        mismatch ? "config" : "stable",
        cfg[0], cfg[1], cfg[2], cfg[3], cfg[4],
        level[0], level[1], level[2], level[3], level[4]);
    if (n <= 0 || unsigned(n) >= size) { text[0] = 0; return -EOVERFLOW; }
    return n;
}
template<class Window>
int status(char *text, unsigned size, bool (*busy)()) {
    if (!text || !size) return -EINVAL;
    text[0] = 0;
    if (!busy || size < 2) return -EINVAL;
    if (!profile()) return -ENOTSUP;
    return observe<Window>(text,size,busy);
}
} // namespace nx_audio
