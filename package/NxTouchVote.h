// SPDX-License-Identifier: BSD-2-Clause-Patent
// Observe one existing NX729J L14B request. Never submit a command, change
// a rail, acknowledge an IRQ or repair state inherited from another caller.
#pragma once
#include "QcomRpmh.h"

namespace nxtouch {
// The backend covers APPS DRV2 at 0x17a20000, not the TCS window. lease()
// is a nonzero, non-reused token for continuous exclusive ownership of the
// active group, zero otherwise. The owner must serialize load/store under
// that lease through the final readback. An idle register is not a lease.
template<class Backend>
class TouchVote {
    Backend &io;
    enum class Step { New, Bound, Idle, Armed, Done, Closed };
    Step step = Step::New;
    uint64_t token = 0;
    uint32_t rail = 0, version = 0, irqEnable = 0, status[3]{};
    bool stale = false;
    static constexpr uint32_t group = 0xd00, slot = group + 2 * 0x2a0;
    static constexpr uint32_t active = 1u << 16, trigger = 1u << 24;
    static constexpr uint32_t complete = 1u << 16, issued = 1u << 8;

    // Consume every observation once, including unsuccessful ones.
    bool take(Step expected) {
        const bool ok = step == expected;
        step = Step::Closed;
        return ok;
    }
    bool owned() const { return token && io.lease() == token; }
    bool state(uint32_t control, uint32_t enabled, uint32_t wait, uint32_t pending) {
        if (!owned() || io.load(0) != version || io.load(group) != irqEnable) return false;
        for (unsigned i = 0; i < 3; ++i) {
            const uint32_t base = group + i * 0x2a0;
            if (io.load(base + 0x28) != 1 || io.load(base + 0x24) != (i == 2 ? control : 0) ||
                io.load(base + 0x2c) != (i == 2 ? enabled : 0) ||
                io.load(base + 0x20) != (i == 2 ? wait : 0)) return false;
        }
        return io.load(group + 4) == pending && owned();
    }
    bool commands(Step when) {
        const uint32_t addresses[] = {rail + 8, rail, rail + 4};
        constexpr uint32_t values[] = {7, 3200, 1};
        for (unsigned i = 0; i < 3; ++i) {
            const uint32_t base = slot + 24 * i;
            if (io.load(base + 0x34) != 0x10108 || io.load(base + 0x38) != addresses[i] ||
                io.load(base + 0x3c) != values[i]) return false;
            const uint32_t s = io.load(base + 0x40);
            if (when == Step::Armed) {
                if (s && (s & ~issued) != complete) return false;
                stale |= s != 0;
            } else if (when == Step::Done) {
                if ((s & ~issued) != complete) return false;
                status[i] = s;
            } else if (s != status[i]) return false;
        }
        return owned();
    }

public:
    explicit TouchVote(Backend &backend) : io(backend) {}
    TouchVote(const TouchVote &) = delete;
    TouchVote &operator=(const TouchVote &) = delete;

    // Use the same immutable cmd-db copy as analogSupply(), before freeing it.
    bool bind(const uint8_t *db, size_t bytes) {
        QcomRpmhResource r{};
        if (!take(Step::New) || bytes != 0x20000 ||
            qcom_cmd_db_find(db, bytes, "ldob14", &r) || (r.address >> 16) != 4 ||
            (r.address & 15)) return false;
        // Require one exact VRM entry. Reject duplicate names, alternate
        // addresses for the same name and aliases of any of its four fields.
        const auto word = [](const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; };
        for (unsigned i = 0; i < 8; ++i) {
            const uint8_t *s = db + 8 + 16 * i;
            if (!word(s)) break;
            const size_t start = 144 + word(s + 2), count = word(s + 6);
            if (start > bytes || count > (bytes - start) / 24) return false;
            for (unsigned j = 0; j < count; ++j) {
                const uint8_t *e = db + start + j * 24;
                const uint32_t a = word(e + 16) | word(e + 18) << 16;
                constexpr char name[8] = "ldob14";
                unsigned k = 0;
                while (k < 8 && e[k] == name[k]) ++k;
                if (k != 8 && (a & 0xffff0u) != r.address) continue;
                if (rail || k != 8 || a != r.address || word(s) != 4) return false;
                rail = a;
            }
        }
        if (!rail) return false;
        step = Step::Bound;
        return true;
    }
    // Before the first qcom_rpmh_active_request write. TCS2 is polled.
    bool begin() {
        if (!take(Step::Bound) || !(token = io.lease())) return false;
        version = io.load(0);
        if (((version >> 16) & 255) != 3) return false;
        irqEnable = io.load(group);
        if ((irqEnable & ~3u) || !state(0, 0, 0, 0)) return false;
        step = Step::Idle;
        return true;
    }
    // Immediately before the original final TRIGGER write.
    bool armed() {
        if (!take(Step::Idle) || !state(active, 7, 7, 0) || !commands(Step::Armed) ||
            !state(active, 7, 7, 0)) return false;
        step = Step::Armed;
        return true;
    }
    // After successful polling, before any qcom_rpmh_finish write. A
    // masked IRQ is acceptable only with three fresh completion transitions.
    bool completed() {
        if (!take(Step::Armed) || !owned()) return false;
        const uint32_t irq = io.load(group + 4);
        if ((irq != 4 && (irq || stale)) || !state(active | trigger, 7, 7, irq) ||
            !commands(Step::Done) || !state(active | trigger, 7, 7, irq)) return false;
        step = Step::Done;
        return true;
    }
    // Only after the original finish has cleared CONTROL, CMD_ENABLE and
    // the IRQ. A failed write/readback is uncertain. Never retry it.
    bool restore() {
        if (!take(Step::Done) || !state(0, 0, 7, 0) || !commands(Step::Closed) ||
            !state(0, 0, 7, 0) || io.load(slot + 0x20) != 7 || !owned()) return false;
        return io.store(slot + 0x20, 0) && state(0, 0, 0, 0);
    }
};
} // namespace nxtouch
