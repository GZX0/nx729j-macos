// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxSmmuIsolation.h"
#include <assert.h>

using nx_usb::dma::Isolation;
using nx_usb::dma::inspectIsolation;
using nx_usb::dma::verifyIsolation;

namespace {
constexpr unsigned count = 70;
constexpr uint64_t lease = UINT64_C(0x100000011);
struct Register {
    uint32_t word;
    unsigned reads;
};
struct Bank {
    Register ctl, attr, ext;
    void enable(unsigned vmid) {
        ctl.word = 0xc01027;
        attr.word = 0x1f300 | vmid;
        ext.word = 1;
    }
};
struct Mock {
    Register header[4] = {{0x2c0406, 0}, {0x4c017e69, 0}, {0x60000046, 0}, {0x5111, 0}};
    Bank banks[count]{};
    unsigned reads = 0, fail = 0, change = 0, mask = 1;
    bool ones = false, missing = false;

    Register &reg(unsigned off) {
        assert(!(off & 3));
        if (!off) return header[0];
        if (off >= 0x20 && off <= 0x28) return header[1 + (off - 0x20) / 4];
        if (off >= 0x80000 && !(off & 0xfff) && off <= 0xc5000)
            return banks[(off - 0x80000) / 4096].ctl;
        const bool ext = off >= 0x1800;
        const unsigned i = (off - (ext ? 0x1800 : 0x1000)) / 4;
        assert(i < count && (banks[i].ctl.word & 1));
        return ext ? banks[i].ext : banks[i].attr;
    }
    bool read(unsigned off, uint32_t &value) {
        assert(!fail || reads < fail); // no retries
        Register &r = reg(off);
        ++r.reads;
        if (++reads == fail) {
            if (!missing) value = UINT32_MAX;
            return ones || missing;
        }
        value = r.word ^ (reads == change ? mask : 0u);
        return true;
    }
    Isolation scan() {
        return inspectIsolation([&](uint32_t off, uint32_t &v) { return read(off, v); });
    }
    void check(int expected, unsigned aliases, unsigned first, unsigned unsupported = 0) {
        const auto r = scan();
        assert(r.state == expected && r.aliases == aliases && r.first == first);
        assert(r.unsupported == unsupported);
        unsigned enabled = 0;
        for (const auto &h : header) assert(h.reads == 3);
        for (const auto &b : banks) {
            const unsigned active = b.ctl.word & 1;
            enabled += active;
            assert(b.ctl.reads == 2 && b.attr.reads == 2 * active && b.ext.reads == 2 * active);
        }
        assert(r.enabled == enabled && reads == 12 + 2 * count + 4 * enabled);
    }
};

void layouts() {
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned bit = 0; bit < 32; ++bit) {
            Mock m;
            m.header[i].word ^= 1u << bit;
            assert(m.scan().state == -3 && m.reads == 4);
        }
    }
    Mock m;
    // Dormant firmware bank, inherited display and shared bypass.
    // No pointer or attribute reads for any disabled context.
    m.banks[2].attr.word = 0x1f300;
    m.banks[3].ctl.word = 0xe0;
    m.banks[69].attr.word = 0x10000;
    m.banks[69].ext.word = 1;
    m.check(2, 0, UINT32_MAX);
}

void potentialAliases() {
    for (unsigned i = 0; i < count; ++i) {
        Mock m;
        m.banks[i].enable(0); // no route, still a candidate
        m.check(-6, 1, i);
    }
    Mock all;
    for (auto &b : all.banks) b.enable(0);
    all.check(-6, count, 0);
    Mock mixed;
    mixed.banks[0].enable(7);
    mixed.banks[2].enable(0);
    mixed.banks[3].enable(0);
    mixed.banks[3].attr.word = 0x10000;
    mixed.banks[69].enable(0);
    mixed.banks[69].ext.word = 0; // AArch32, same VMID field
    mixed.check(-6, 3, 2);
    for (unsigned v = 1; v < 256; ++v) {
        Mock m;
        m.banks[69].enable(v);
        m.check(2, 0, UINT32_MAX);
    }
    constexpr uint32_t invalid[] = {0, 2u << 16, 3u << 16, 0x1f700};
    for (uint32_t attr : invalid) {
        Mock m;
        m.banks[0].enable(0);
        m.banks[69].enable(0);
        m.banks[69].attr.word = attr | 1;
        m.check(-5, 1, 0, 1);
    }
    for (unsigned bit = 1; bit < 32; ++bit) {
        Mock m;
        m.banks[2].enable(0);
        m.banks[2].ext.word |= 1u << bit; // MONC, reserved or VMID16
        m.check(-5, 0, UINT32_MAX, 1);
    }
}

void faults() {
    Mock full;
    for (auto &b : full.banks) b.enable(7);
    constexpr unsigned length = 12 + 6 * count;
    for (unsigned i = 1; i <= length; ++i) {
        for (unsigned mode = 0; mode < 3; ++mode) {
            Mock m = full;
            m.fail = i;
            m.ones = mode == 1;
            m.missing = mode == 2;
            const auto r = m.scan();
            assert(r.state == -2 && !r.enabled && !r.aliases && r.first == UINT32_MAX);
            assert(m.reads == i);
        }
    }
    // Changes on every second-pass bank field and both later geometry
    // checks, including transitions to or from an enabled bank.
    for (unsigned i = 5 + 3 * count; i <= length; ++i) {
        Mock m = full;
        m.change = i;
        assert(m.scan().state == -4);
    }
    Mock late;
    late.change = 8 + 2 * count;
    assert(late.scan().state == -4);
}

struct Bus {
    unsigned checks = 0, loss = 0;
    bool lockedEntry = false;
    bool peripheralHeld(uint64_t id) {
        assert(!loss || checks < loss);
        return ++checks != loss && id == lease;
    }
    bool isolatedVm(uint64_t id) {
        assert(id == lease && (!loss || checks < loss));
        return ++checks != loss && !lockedEntry;
    }
    bool verify(Mock &m, uint64_t id = lease) {
        return verifyIsolation(*this, id, [&](uint32_t off, uint32_t &value) {
            assert(!loss || checks < loss);
            return m.read(off, value);
        });
    }
};

void grants() {
    Bus ok;
    Mock safe;
    assert(ok.verify(safe));
    assert(ok.checks == 2 * (safe.reads + 2));
    for (unsigned i = 1; i <= ok.checks; ++i) {
        Bus b;
        b.loss = i;
        Mock m;
        assert(!b.verify(m) && b.checks == i);
    }
    Bus b;
    Mock m;
    assert(!b.verify(m, 0) && !b.checks);
    assert(!b.verify(m, 17) && !m.reads);
    b.lockedEntry = true;
    assert(!b.verify(m) && !m.reads);
    b.lockedEntry = false;
    m.banks[69].enable(0);
    assert(!b.verify(m));
}
} // namespace

int main() {
    layouts();
    potentialAliases();
    faults();
    grants();
    return 0;
}
