// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxTypeC.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

uint32_t nx_usb::ObserverGuard::state = 0;

namespace {
using namespace nx_port_live;
bool is(const char *s, const char *expected) { return !strcmp(s, expected); }

// R5 development notes, reports/nx729j-usb-linux-comparison.md. The PD
// and USB partner states below are synthetic, not hardware observations.
constexpr nx_usb::Sense pc{2, 0x5147, 0x02ae, 2, 2, 0x19, 0xa9};
constexpr uint32_t usb = (1u << 19) | (1u << 21), source = 1u << 20;

void unplugAndReplug() {
    auto s = decode(pc);
    assert(s.state == 2 && s.attach == Status::Attached);
    assert(is(s.cc, "cc1") && is(s.power, "sink") && is(s.vbus, "present"));
    assert(is(s.dp, "unknown") && is(s.data, "unknown"));
    link(s, true, usb | (1u << 29), false);
    assert(is(s.data, "device") && is(s.dp, "inactive"));
    auto reverse = pc;
    reverse.misc |= 2;
    s = decode(reverse);
    assert(is(s.cc, "cc2") && is(s.data, "unknown"));
    s = decode({2, 0x5147, 0x02ae, 2, 0, 0xc0, 0});
    assert(s.attach == Status::Detached && is(s.vbus, "absent"));
    link(s, true, usb | (2u << 29), false); // stale UCSI response
    assert(is(s.cc, "none") && is(s.power, "none") && is(s.data, "none"));
    s = decode({2, 0x5147, 0x02ae, 2, 0, 0x20, 0x6b});
    assert(is(s.power, "source") && is(s.vbus, "present") && is(s.cc, "cc2"));
    assert(is(s.data, "unknown"));
    link(s, true, usb | source | (4u << 29), false);
    assert(is(s.data, "host"));
    link(s, false, usb | source | (4u << 29), false);
    assert(is(s.data, "unknown") && !s.ucsiValid && !s.ucsi);
}

void partners() {
    // A PD dock can source power while the phone is a USB data host.
    for (unsigned p = 0; p < 8; ++p) {
        auto s = decode(pc);
        const uint32_t status = usb | (p << 29) | (3u << 16);
        link(s, true, status, true);
        assert(is(s.power, "sink") && is(s.dp, "active") && s.ucsiValid);
        assert(is(s.data, p == 1 ? "device" : p == 2 || p == 4 ? "host" : "unknown"));
        const uint32_t reject[] = {status ^ source, status ^ (1u << 19), status ^ (1u << 21)};
        for (auto v : reject) {
            link(s, true, v, false);
            assert(is(s.data, "unknown"));
        }
    }
}

void invalid() {
    for (int state = -7; state < 2; ++state) {
        auto raw = pc;
        raw.state = state;
        const auto s = decode(raw);
        assert(s.state == state && s.attach == Status::Unknown);
    }
    for (unsigned i = 0; i < 10; ++i) {
        auto raw = pc;
        switch (i) {
        case 0: raw.model = 0; break;
        case 1: raw.kind = 0; break;
        case 2: raw.misc ^= 1; break;
        case 3: raw.misc ^= 8; break;
        case 4: raw.misc |= 16; break;
        case 5: raw.sm = 0xc0; break;
        case 6: raw.sm = 0; break;
        case 7: raw.sink = 6; break;
        case 8: raw.misc = 0; raw.sm = 0; raw.sink = 0; break;
        case 9: raw.misc |= 256; break;
        }
        auto s = decode(raw);
        link(s, true, usb | (1u << 29), false);
        assert(s.attach == Status::Unknown && is(s.cc, "unknown") && is(s.power, "unknown"));
        assert(is(s.vbus, i == 4 ? "error" : "unknown") && is(s.data, "unknown"));
    }
}

void output() {
    char text[256]{};
    const auto s = decode(pc);
    const int n = nx_port_live::format(text, sizeof text, s, snprintf);
    assert(n > 0 && unsigned(n) == strlen(text));
    assert(strstr(text, "attached=yes cc=cc1 power=sink vbus=present data=unknown dp=unknown"));
    assert(strstr(text, "model=5147 kind=02ae sink=02 sm=19 misc=a9"));
    assert(nx_port_live::format(text, n + 1, s, snprintf) == n);
    assert(nx_port_live::format(text, n, s, snprintf) < 0 && !text[0]);
    assert(nx_port_live::format(nullptr, 0, s, snprintf) < 0);
}

void live() {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    const br_arbiter a{core, cnfg, 0};
    core[0] = 0x70000001;
    core[BR_FEATURES / 4] = 768;
    core[BR_APID_MAP / 4] = 0x170100;
    core[BR_APID_MAP / 4 + 767] = 0x1072b00;
    unsigned calls = 0;
    int error = 0;
    auto read = [&](int apid, uint8_t offset, uint8_t *value) {
        constexpr unsigned regs[] = {4, 5, 4, 5, 11, 6, 10, 11};
        constexpr uint8_t bytes[] = {0x51, 0x47, 2, 0xae, 0xa9, 2, 0x19, 0xa9};
        const unsigned i = error ? 0 : calls % 8;
        ++calls;
        assert(apid == (i < 2 ? 0 : 767) && offset == regs[i]);
        *value = bytes[i];
        return error;
    };
    {
        nx_usb::ObserverGuard held;
        assert(held.ready() && sample(a, read).state == -8 && !calls);
    }
    assert(sample(a, read).attach == Status::Attached && calls == 16);
    error = 2;
    assert(sample(a, read).state == -4 && calls == 17);
    error = 1;
    assert(sample(a, read).state == -3 && calls == 18);
    assert(sample(a, read).state == -8 && calls == 18);
}
} // namespace

int main() {
    unplugAndReplug();
    partners();
    invalid();
    output();
    live();
    return 0;
}
