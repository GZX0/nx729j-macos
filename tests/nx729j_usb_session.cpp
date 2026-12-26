// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbSession.h"
#include <assert.h>

using nx_usb::HsSession;
using nx_usb::Vbus;

namespace {
constexpr uint64_t lease = UINT64_C(0x100000009);
constexpr uint64_t dwc = 0x0a60c000, hs = 0x0a6f8810;
constexpr uint32_t idle = 0x10000000, enabled = 0x10100000;
enum class Stage { DryRun, Enable, Restore };
enum class Access { Lease, Path, Voltage, Read, Write };

struct Bus {
    // Wire capture, plus a synthetic independent board grant and
    // physical detector. The pre-init DCFG is deliberately not HS.
    uint32_t id = 0x33313130, hw = 0x4020400a, ctl = 0x102001, gsts = 0x7e800000;
    uint32_t dev = 0xf00000, status = 0xd24a74, cfg = 4;
    uint32_t general = 4, high = idle, super = 0;
    bool held = true, path = true;
    Vbus vbus = Vbus::Present;
    unsigned calls = 0, writes = 0, deviceReads = 0, failAt = 0;
    unsigned powerChecks = 0, detachAt = 0, ctlReads = 0, changeAt = 0;
    bool failed = false, ones = false, drop = false, corrupt = false;
    Access fault = Access::Lease;

    bool fail(Access op) {
        // No MMIO or detector access after the first failed operation.
        assert(!failed || op == Access::Lease);
        if (++calls != failAt) return false;
        fault = op;
        failed = true;
        return true;
    }
    bool peripheralHeld(uint64_t id) {
        assert(id == lease);
        if (fail(Access::Lease)) held = false;
        return held;
    }
    bool hsPeripheralReady(uint64_t id) {
        assert(id == lease && held);
        return !fail(Access::Path) && path;
    }
    Vbus physicalVbus(uint64_t id) {
        assert(id == lease && held && path);
        if (fail(Access::Voltage)) return Vbus::Unknown;
        if (++powerChecks == detachAt) vbus = Vbus::Absent;
        return vbus;
    }
    bool readPhysical(uint64_t pa, uint32_t &word) {
        assert(held && path);
        if (fail(Access::Read)) {
            word = UINT32_MAX;
            return ones;
        }
        if (pa >= dwc + 0x700 && pa < dwc + 0x800) {
            assert((ctl & 0x3800) == 0x2000 && !(gsts & 3));
            ++deviceReads;
        }
        switch (pa) {
        case dwc + 0x120: word = id; break;
        case dwc + 0x140: word = hw; break;
        case dwc + 0x110:
            if (++ctlReads == changeAt) ctl ^= 1;
            word = ctl;
            break;
        case dwc + 0x118: word = gsts; break;
        case dwc + 0x704: word = dev; break;
        case dwc + 0x70c: word = status; break;
        case dwc + 0x700: word = cfg; break;
        case 0x0a6f8808: word = general; break;
        case 0x0a6f8830: word = super; break;
        case hs: word = high; break;
        default: assert(false); return false;
        }
        return true;
    }
    bool writeScratch(uint64_t pa, uint32_t word) {
        assert(held && path && pa == hs && general == 4 && super == 0);
        assert((ctl & 0x3800) == 0x2000 && !(gsts & 3) && !(dev >> 30));
        assert((status & 0xc20000) == 0xc20000 && !(cfg & 7));
        if (!writes) {
            assert(vbus == Vbus::Present && high == idle && word == enabled);
        } else {
            assert(writes == 1 && vbus != Vbus::Unknown && high == enabled && word == idle);
        }
        ++writes;
        if (!drop) high = corrupt ? word ^ 4u : word;
        return !fail(Access::Write); // even a reported failure may land
    }
};

using Session = HsSession<Bus>;

void prepare(Bus &b, Session &s, Stage stage) {
    if (stage != Stage::DryRun) {
        assert(s.eligible(lease) && s.eligible(lease) && !b.writes);
        b.cfg = 16u << 17; // initDevice cleared speed and address
        if (stage == Stage::Restore) {
            assert(s.begin(lease) && s.active() && b.high == enabled);
            b.cfg |= 42u << 3; // SET_ADDRESS before halt
        }
    }
    b.calls = b.deviceReads = b.powerChecks = b.ctlReads = 0;
}

bool run(Session &s, Stage stage, uint64_t id = lease) {
    switch (stage) {
    case Stage::DryRun: return s.eligible(id);
    case Stage::Enable: return s.begin(id);
    case Stage::Restore: return s.restore(id);
    }
    return false;
}

void noRetry(Bus &b, Session &s) {
    const unsigned count = b.calls;
    assert(!s.active() && !s.eligible(lease) && !s.begin(lease) && !s.restore(lease));
    assert(count == b.calls);
}

// Fail each lease check, voltage sample, board attestation, register
// read and write before, at and after each transition.
void inject(Stage stage, bool ones) {
    for (unsigned i = 1; i < 256; ++i) {
        Bus b;
        Session s(b);
        prepare(b, s, stage);
        b.failAt = i;
        b.ones = ones;
        const bool ok = run(s, stage);
        if (!b.failed) {
            assert(ok && i == b.calls + 1);
            return;
        }
        assert(!ok && s.retained() == (stage == Stage::Restore || b.writes != 0));
        if (b.fault == Access::Write) assert(b.writes == (stage == Stage::Enable ? 1u : 2u));
        noRetry(b, s);
    }
    assert(false);
}

void reject(Stage stage) {
    for (unsigned i = 0; i <= 28; ++i) {
        Bus b;
        Session s(b);
        prepare(b, s, stage);
        const unsigned writes = b.writes;
        uint64_t id = lease;
        switch (i) {
        case 0: b.held = false; break;
        case 1: b.path = false; break;
        case 2: b.vbus = Vbus::Unknown; break;
        case 3: b.id ^= 1; break;
        case 4: b.hw ^= 1; break;
        case 5: b.ctl = 0x1000; break;
        case 6: b.ctl = 0x3000; break;
        case 7: b.ctl |= 1u << 11; break;
        case 8: b.gsts |= 1; break;
        case 9: b.gsts |= 2; break;
        case 10: b.gsts |= 1u << 4; break;
        case 11: b.dev |= 1u << 31; break;
        case 12: b.dev |= 1u << 30; break;
        case 13: b.status &= ~(1u << 22); break;
        case 14: b.status &= ~(1u << 23); break;
        case 15: b.status &= ~(1u << 17); break;
        case 16: b.status |= 1u << 24; break;
        case 17: b.status |= 1u << 25; break;
        case 18: b.status |= 1u << 29; break;
        case 19: b.general |= 1; break;
        case 20: b.high ^= 1u << 28; break;
        case 21: b.high ^= 1u << 20; break;
        case 22: b.high ^= 1; break;
        case 23: b.super = 1u << 24; break;
        case 24: b.super = 1; break;
        case 25: b.changeAt = 2; break;
        case 26: b.detachAt = 2; break;
        case 27: b.detachAt = 3; break;
        case 28: id = 0; break;
        }
        assert(!run(s, stage, id) && b.writes == writes);
        if (i <= 10) assert(!b.deviceReads);
        assert(s.retained() == (stage == Stage::Restore));
        noRetry(b, s);
    }
}

void transition(Stage stage) {
    for (unsigned i = 0; i <= 7; ++i) {
        Bus b;
        Session s(b);
        prepare(b, s, stage);
        const unsigned writes = b.writes;
        uint64_t id = lease;
        switch (i) {
        case 0: id = 9; break; // same low word, different generation
        case 1: b.cfg |= 4; break;
        case 2: b.cfg |= 1; break;
        case 3: b.drop = true; break;
        case 4: b.corrupt = true; break;
        case 5: b.changeAt = 3; break;
        case 6: b.detachAt = 4; break;
        case 7: b.detachAt = 5; break;
        }
        assert(!run(s, stage, id) && b.writes == writes + (i >= 3));
        assert(s.retained() == (stage == Stage::Restore || i >= 3));
        noRetry(b, s);
    }
}

void lifecycle() {
    for (unsigned i = 0; i < 2; ++i) {
        Bus b;
        Session s(b);
        assert(!s.begin(lease) && !s.restore(lease) && !b.calls);
        prepare(b, s, Stage::Restore);
        assert(!s.begin(lease) && !s.eligible(lease) && !b.calls);
        if (i) b.vbus = Vbus::Absent; // detached but still powered and leased
        assert(s.restore(lease) && !s.retained() && b.writes == 2 && b.high == idle);
        noRetry(b, s);
    }
    Bus b;
    {
        Session s(b);
        prepare(b, s, Stage::Restore);
    }
    assert(b.writes == 1 && b.high == enabled && !b.calls);
    for (unsigned i = 0; i < 4; ++i) {
        Bus other;
        Session s(other);
        if (i == 0) {
            other.vbus = Vbus::Absent;
            assert(!s.eligible(lease));
        } else if (i == 1) {
            assert(s.eligible(lease) && !s.eligible(9));
        } else {
            prepare(other, s, Stage::Enable);
            if (i == 2) other.cfg |= 1u << 3;
            else other.vbus = Vbus::Absent;
            assert(!s.begin(lease));
        }
        assert(!other.writes);
        noRetry(other, s);
    }
}
} // namespace

int main() {
    constexpr Stage stages[] = {Stage::DryRun, Stage::Enable, Stage::Restore};
    for (Stage stage : stages) {
        reject(stage);
        inject(stage, false);
        inject(stage, true);
        if (stage != Stage::DryRun) transition(stage);
    }
    lifecycle();
    return 0;
}
