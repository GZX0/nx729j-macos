// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single, binary, flow-controlled USB CDC ACM channel. The caller holds
// the same lock for the gadget callbacks and the user pipe. Keep this
// object off the kernel stack. No console, command parser, or HID path.
#pragma once
#include <stdint.h>

namespace nx_usb {
class Acm {
    static constexpr unsigned limit = 32768;
    struct Ring {
        uint8_t data[limit];
        unsigned head, used;
        unsigned room() const { return limit - used; }
        unsigned push(const uint8_t *in, unsigned count) {
            if (count > room()) count = room();
            for (unsigned i = 0; i < count; ++i) data[(head + used + i) % limit] = in[i];
            used += count;
            return count;
        }
        unsigned pop(uint8_t *out, unsigned count) {
            if (count > used) count = used;
            for (unsigned i = 0; i < count; ++i) out[i] = data[(head + i) % limit];
            head = (head + count) % limit;
            used -= count;
            return count;
        }
        void clear() { head = used = 0; }
    };
    Ring in{}, out{};
    uint64_t epoch = 0;
    bool dtr = false, claimed = false, closed = true;
public:
    static constexpr bool network=false;
    // A single local reader/writer per DTR assertion. A stale file handle
    // cannot read from or inject into a later SSH exchange.
    uint64_t acquire() {
        if (closed || claimed) return 0;
        claimed = true;
        return epoch;
    }
    bool live(uint64_t id) const { return id && id == epoch && claimed && !closed; }
    bool lineOpen() const { return dtr && !closed; }
    bool inUse() const { return live(epoch); }
    void close(uint64_t id) {
        if (live(id)) stop();
    }
    void stop() {
        closed = true;
        in.clear();
        out.clear();
    }
    unsigned read(uint64_t id, uint8_t *p, unsigned n) {
        return live(id) && p ? out.pop(p, n) : 0;
    }
    unsigned write(uint64_t id, const uint8_t *p, unsigned n) {
        return live(id) && p ? in.push(p, n) : 0;
    }
    unsigned readable(uint64_t id) const { return live(id) ? out.used : 0; }
    unsigned writable(uint64_t id) const { return live(id) ? in.room() : 0; }

    // Gadget HAL. DTR, not RTS, marks a connection. Do not queue OUT
    // transfers until the foreground relay has opened its side.
    void lineState(unsigned port, uint16_t state) {
        if (port || dtr == bool(state & 1u)) return;
        stop();
        dtr = state & 1u;
        if (dtr && epoch != UINT64_MAX) {
            ++epoch;
            claimed = closed = false;
        }
    }
    unsigned rxSpace(unsigned port) const { return port ? 0 : writableOut(); }
    void rxData(unsigned port, const uint8_t *p, unsigned n) {
        if (port || !live(epoch)) return;
        if (!p || n > out.room()) { stop(); return; }
        out.push(p, n);
    }
    unsigned txFill(unsigned port, uint8_t *p, unsigned n) {
        return !port && p && live(epoch) ? in.pop(p, n) : 0;
    }

    // Unreachable in the dedicated descriptor set. NCM is deliberately off.
    unsigned netTxNext(uint8_t *, unsigned) { return 0; }
    unsigned netRxSpace() { return 0; }
    bool netRxFrame(const uint8_t *, unsigned) { return false; }
    void netRxDone() {}
    void netLink(bool, uint32_t) {}
private:
    unsigned writableOut() const { return live(epoch) ? out.room() : 0; }
};
} // namespace nx_usb
