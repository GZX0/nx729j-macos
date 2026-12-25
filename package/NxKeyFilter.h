// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J physical buttons, sampled every 10 ms. No timers or I/O here.
#pragma once
#include <stdint.h>

namespace nxkeys {
// mask is the complete desired Consumer Control state, including releases.
// shortcut is an edge, true only on the final release of a valid chord.
struct Result { unsigned mask; bool shortcut; };

struct Filter {
private:
    static constexpr unsigned power = 2, volumes = 4 | 8;
    static constexpr unsigned debounce = 20, maxGap = 40, pairWindow = 120;
    static constexpr unsigned minOverlap = 40, maxChord = 700, maxVolumeHold = 10000;
    enum Phase { Unarmed, Idle, Waiting, Passing, Together, Releasing, Blocked };
    Phase phase = Unarmed;
    bool seen = false;
    unsigned previous = 0, stable = 0, single = 0;
    uint64_t lastMs = 0, changed = 0, edges[3] = {}, firstMs = 0, bothMs = 0;

    void begin(unsigned volume, uint64_t now) {
        single = volume;
        firstMs = bothMs = now;
        phase = volume == volumes ? Together : Waiting;
    }

public:
    Result sample(unsigned raw, bool valid, uint64_t nowMs) {
        // Lost samples are not evidence of a lift. Release any published
        // key immediately and require fresh, stable idle before rearming.
        if (!valid || (raw & ~(power | volumes))) {
            *this = Filter{};
            return {};
        }
        if (seen && (nowMs < lastMs || nowMs - lastMs > maxGap)) *this = Filter{};
        if (!seen || previous != raw) changed = nowMs;
        seen = true;
        lastMs = nowMs;
        const bool quiet = !raw && nowMs - changed >= debounce;
        if (phase == Unarmed) {
            previous = raw;
            if (quiet) phase = Idle;
            return {};
        }
        // Bounce on one pin must not restart another pin's debounce.
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned bit = power << i;
            if ((previous ^ raw) & bit) edges[i] = nowMs;
            if (((stable ^ raw) & bit) && nowMs - edges[i] >= debounce) stable ^= bit;
        }
        previous = raw;
        // Even transient power activity vetoes a chord. The power report
        // itself follows the debounced level with no artificial hold.
        if ((raw | stable) & power) phase = Blocked;
        const unsigned volume = stable & volumes;
        if (phase == Idle && volume) begin(volume, nowMs);
        if (phase == Waiting || phase == Passing) {
            const bool waiting = phase == Waiting;
            if (!(volume & single)) {
                // A tap ending inside the pairing window still needs one
                // down report. The next sample supplies its release.
                const unsigned tap = waiting ? single : 0;
                phase = Idle;
                if (volume) begin(volume, nowMs);
                return {tap, false};
            }
            if (volume == volumes) {
                if (waiting && nowMs - firstMs <= pairWindow) {
                    phase = Together;
                    bothMs = nowMs;
                } else {
                    // A late second key must not turn an already forwarded
                    // volume press into a shortcut or generate a second tap.
                    phase = Blocked;
                }
            } else if (nowMs - firstMs >= maxVolumeHold) {
                phase = Blocked; // bound auto-repeat if a volume input sticks
            } else if (nowMs - firstMs >= pairWindow) {
                phase = Passing;
                return {single, false};
            }
        }
        if (phase == Together || phase == Releasing) {
            if (nowMs - firstMs > maxChord || (nowMs - bothMs < minOverlap && volume != volumes)) {
                phase = Blocked;
            } else if (!volume) {
                phase = quiet ? Idle : Blocked;
                return {0, quiet};
            } else if (phase == Together && volume != volumes) {
                single = volume;
                phase = Releasing;
            } else if (phase == Releasing && volume != single) {
                phase = Blocked; // a released key was pressed again
            }
        }
        if (phase == Blocked && quiet) phase = Idle;
        return {stable & power, false};
    }
};
} // namespace nxkeys
