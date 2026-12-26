// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbFifo.h"
#include <assert.h>

using namespace nx_usb;
using Status = FifoStatus;

// Real NX729J Link sample. Wire layouts below are synthetic fixtures.
constexpr Report link{Halted, 0xa00, 0, 7, 3, 0x33313130, 0x102001, 0x4020400a,
                      0xf00000, 0xd2b8b4, 0x10420086};
constexpr uint32_t fifo(uint32_t start, uint32_t words) { return (start << 16) | words; }
constexpr Wire split{2, 0, 1 << 15, 0, (197u << 16) | 83, 0, 0, 0, 0,
                     fifo(0, 11), fifo(11, 5), fifo(16, 67), fifo(0, 197)};
constexpr Wire shared{2, 0, (1 << 23) | (1 << 15), 280u << 16, 0, 0, 0, 0, 0,
                      fifo(197, 11), fifo(208, 5), fifo(213, 67), fifo(0, 197)};
constexpr uint32_t Wire::*fields[] = {&Wire::tx0, &Wire::tx1, &Wire::tx2, &Wire::rx};
constexpr unsigned depth[] = {11, 5, 67, 197};
constexpr Status tooSmall[] = {Status::Tx0, Status::Tx1, Status::Tx2, Status::Rx};

static void gates() {
    // Wire entry 2. Session bits are evaluated independently by the owner.
    auto measured = link;
    measured.status = 0xd24a74;
    const Wire wire{2, 0x7e800000, 0x1092486, 0x1834003f, 0x8a00d86, 0, 4, 0x10000000, 0,
                    0x43, 0x43030d, 0x3500083, 0x313};
    assert(auditFifos(measured, wire) == Status::Ok);
    assert(auditFifos(link, split) == Status::Ok);
    assert(auditFifos(link, shared) == Status::Ok);
    for (unsigned bit = 0; bit < 32; ++bit) {
        auto w = split;
        w.events = 1u << bit; // includes EHB, reserved bits and partial events
        assert(auditFifos(link, w) == Status::Events);
    }
    for (unsigned bit = 0; bit < 8; ++bit) {
        auto w = split;
        w.gsts = 1u << bit;
        if (w.gsts & 0xf3) assert(auditFifos(link, w) == Status::NotIdle);
    }
    for (unsigned scenario = 0; scenario < 18; ++scenario) {
        auto r = link;
        auto w = split;
        switch (scenario) {
            case 0: w.state = -4; break;
            case 1: w.hw1 = UINT32_MAX; break;
            case 2: w.hw6 = UINT32_MAX; break;
            case 3: w.hw7 = UINT32_MAX; break;
            case 4: r.status &= ~(1u << 17); break;
            case 5: r.status &= ~(1u << 22); break;
            case 6: r.status &= ~(1u << 23); break;
            case 7: r.status |= 1u << 24; break;
            case 8: r.status |= 1u << 25; break;
            case 9: r.status |= 1u << 29; break;
            case 10: r.dev |= 1u << 30; break;
            case 11: r.dev |= 1u << 31; break;
            case 12: r.state = Active; break;
            case 13: r.pipe = 3; break;
            case 14: r.reset = 1; break;
            case 15: r.ctl ^= 0x3000; break;
            case 16: r.ref = 2; break;
            case 17: r.off ^= 1; break;
        }
        assert(auditFifos(r, w) == (scenario < 4 ? Status::Snapshot : Status::NotIdle));
    }
    for (unsigned scenario = 0; scenario < 10; ++scenario) {
        auto r = link;
        auto w = split;
        switch (scenario) {
            case 0: r.id ^= 1; break;
            case 1: r.hw ^= 2; break;
            case 2: r.hw ^= 0x6000; break;
            case 3: r.hw ^= 0x600000; break;
            case 4: r.hw ^= 0x60000000; break;
            case 5: r.cap &= ~0xcu; break;
            case 6: r.cap ^= 0xcu; break;
            case 7: r.cap = (2u << 18) | (5u << 12) | 6; break; // two IN
            case 8: r.cap = (3u << 18) | (5u << 12) | 6; break; // two OUT
            case 9: w.hw1 = 0; break; // no event ring
        }
        assert(auditFifos(r, w) == Status::Capability);
    }
    auto r = link;
    r.cap = (3u << 18) | (6u << 12) | 6;
    assert(auditFifos(r, shared) == Status::Ok);
}

static void protocol() {
    for (unsigned speed = 0; speed < 8; ++speed) {
        auto r = link;
        r.status = (link.status & ~7u) | speed;
        assert(auditFifos(r, split) == Status::Ok); // halted, stale speed
        assert(acmDeviceConfig((16u << 17) | speed) == (speed == 0));
        assert(acmConnectedSpeed(speed) == (speed == 0 || speed == 1 || speed == 3));
    }
    assert(!acmConnectedSpeed(8) && !acmConnectedSpeed(UINT32_MAX));
    assert(!acmDeviceConfig(UINT32_MAX));
}

static void bounds(Wire w) {
    for (unsigned i = 0; i < 4; ++i) {
        auto f = fields[i];
        const uint32_t original = w.*f;
        for (unsigned n = 0; n < depth[i]; ++n) {
            w.*f = (original & 0xffff0000) | n;
            assert(auditFifos(link, w) == tooSmall[i]);
        }
        w.*f = original | 0x8000;
        assert(auditFifos(link, w) == Status::Layout);
        w.*f = fifo(65535, depth[i]);
        assert(auditFifos(link, w) == Status::Range);
        w.*f = original;
    }
    // Tighten either RAM by one word. An unrelated RAM cannot cover it.
    if (w.hw1 & (1u << 23)) {
        w.hw7 = 0xfffefffe;
        w.hw6 -= 1u << 16;
        assert(auditFifos(link, w) == Status::Range);
        w.hw6 = 0xffff;
        assert(auditFifos(link, w) == Status::Layout);
    } else {
        w.hw6 = 0xfffe0000;
        --w.hw7;
        assert(auditFifos(link, w) == Status::Range);
        w.hw7 = split.hw7 - (1u << 16);
        assert(auditFifos(link, w) == Status::Range);
        w.hw7 = split.hw7 & 0xffff;
        assert(auditFifos(link, w) == Status::Layout);
        w.hw7 = split.hw7 & 0xffff0000;
        assert(auditFifos(link, w) == Status::Layout);
    }
}

static void overlaps() {
    Wire w = shared;
    w.hw6 = 2048u << 16;
    // Reverse order and gaps are legal. Exercise each pair of FIFOs,
    // exact adjacency, a one-word collision and complete containment.
    for (unsigned i = 0; i < 4; ++i) w.*fields[i] = fifo(1536 - 512 * i, depth[i]);
    assert(auditFifos(link, w) == Status::Ok);
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < i; ++j) {
            auto a = w;
            const uint32_t end = (w.*fields[j] >> 16) + depth[j];
            a.*fields[i] = fifo(end, depth[i]);
            assert(auditFifos(link, a) == Status::Ok);
            a.*fields[i] -= 1u << 16;
            assert(auditFifos(link, a) == Status::Overlap);
            a.*fields[i] = fifo(w.*fields[j] >> 16, depth[i]);
            assert(auditFifos(link, a) == Status::Overlap);
        }
    }
    w = split;
    w.hw7 = 0xffff0053;
    w.rx = fifo(0xffff - 197, 197);
    assert(auditFifos(link, w) == Status::Ok);
    w.rx += 1u << 16;
    assert(auditFifos(link, w) == Status::Range);
}

int main() {
    gates();
    protocol();
    bounds(split);
    bounds(shared);
    overlaps();
    // A valid inherited layout cannot vouch for a post-reset sample.
    auto w = split;
    assert(auditFifos(link, w) == Status::Ok);
    --w.tx2;
    assert(auditFifos(link, w) == Status::Tx2);
}
