// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../package/NxFanSense.h"
#include "../package/TouchBoard.h"
#include <assert.h>
#include <string.h>

using namespace nx_fan;
static_assert(tachAddress == TB_TLMM_BASE + 174u * TB_GPIO_STRIDE, "wrong TLMM pin");

// This mock cannot write. Any extra read, including a status/IRQ read, fails.
struct Bus {
    bool mapped;
    uint32_t first, io, last;
    unsigned opened = 0, closed = 0, reads = 0;
};
static Bus bus;
struct Pin {
    bool open(uint64_t pa) {
        assert(pa == 0x0f1ae000 && !bus.opened);
        ++bus.opened;
        return bus.mapped;
    }
    uint32_t read(unsigned offset) const {
        assert(bus.mapped && bus.opened && !bus.closed);
        const unsigned i = bus.reads++;
        if (i == 0) { assert(offset == 0); return bus.first; }
        if (i == 1 && bus.first == 0x1c3) { assert(offset == 4); return bus.io; }
        assert(offset == 0 && i == (bus.first == 0x1c3 ? 2u : 1u));
        return bus.last;
    }
    ~Pin() { ++bus.closed; }
};

static void check(Bus fixture, unsigned reads, const char *expectedText, Pwm pwm = {}) {
    bus = fixture;
    Snapshot sample = nx_fan::sample<Pin>(pwm);
    assert(bus.opened == 1 && bus.closed == 1 && bus.reads == reads);
    char text[96] = "old snapshot";
    const int n = sample.report(text, sizeof text);
    if (expectedText) {
        assert(n == int(strlen(expectedText)) && !strcmp(text, expectedText));
        assert(sample.report(text, n + 1) == n && !strcmp(text, expectedText));
        assert(sample.report(text, n) == -EOVERFLOW && text[0] == 0);
    } else {
        assert(n == -EIO && text[0] == 0);
    }
}

int main() {
    assert((tb_pin_cfg(0, 7) | 3u) == expected);
    check({false, 0, 0, 0}, 0, nullptr);
    check({true, ~0u, 1, ~0u}, 1, nullptr);
    check({true, expected, 1, ~0u}, 3, nullptr);
    check({true, expected, ~0u, expected}, 3, nullptr);
    check({true, expected, ~0u, 0x1c7}, 3, nullptr);
    check({true, expected, 4, expected}, 3, nullptr);
    check({true, expected, 2, expected}, 3, "FAN st=ok cfg=1c3 level=0 pwm_en=na rpm=na");
    check({true, expected, 3, expected}, 3, "FAN st=ok cfg=1c3 level=1 pwm_en=na rpm=na");
    check({true, 0, 0, 0}, 2, "FAN st=pull cfg=000 level=na pwm_en=na rpm=na");
    check({true, 0x1c7, 1, 0x1c7}, 2, "FAN st=mux cfg=1c7 level=na pwm_en=na rpm=na");
    check({true, 0x3c3, 1, 0x3c3}, 2, "FAN st=output cfg=3c3 level=na pwm_en=na rpm=na");
    check({true, 0x1c0, 1, 0x1c0}, 2, "FAN st=pull cfg=1c0 level=na pwm_en=na rpm=na");
    check({true, 0x083, 1, 0x083}, 2, "FAN st=unknown cfg=083 level=na pwm_en=na rpm=na");
    check({true, 0x9c3, 1, 0x9c3}, 2, "FAN st=unknown cfg=1c3 level=na pwm_en=na rpm=na");
    check({true, expected, 1, 0x9c3}, 3, "FAN st=changed cfg=1c3 level=na pwm_en=na rpm=na");
    check({true, 0x3c3, 1, expected}, 2, "FAN st=changed cfg=3c3 level=na pwm_en=na rpm=na");

    const Bus high{true, expected, 1, expected};
    check(high, 3, "FAN st=ok cfg=1c3 level=1 pwm_en=0 rpm=na", {true, 0x1eb, 0x46, 4, 4});
    check(high, 3, "FAN st=ok cfg=1c3 level=1 pwm_en=1 rpm=na", {true, 0x1eb, 0x46, 0x84, 0x84});
    const Pwm invalid[] = {
        {false, 0x1eb, 0x46, 0, 0}, {true, 0x0eb, 0x46, 0, 0}, {true, 0x190, 0x46, 0x80, 0x80},
        {true, 0x1eb, 0x45, 0, 0}, {true, 0x1eb, 0x46, 4, 0x84}, {true, 0x1eb, 0x46, 0xff, 0xff},
        {true, 0x1eb, 0x46, 0x86, 0x86}, {true, 0x1eb, 0x46, 0x184, 0x184}
    };
    for (const auto &pwm : invalid)
        check(high, 3, "FAN st=ok cfg=1c3 level=1 pwm_en=na rpm=na", pwm);
    for (unsigned cfg = 0; cfg < 1024; ++cfg) {
        const Snapshot s = decode(cfg, 1, cfg);
        assert((s.state == State::Ok) == (cfg == expected));
        assert(s.level == (cfg == expected ? 1 : -1));
    }
    const auto s = decode(expected, 1, expected);
    char tiny[] = "x";
    assert(s.report(nullptr, 1) == -EINVAL);
    assert(s.report(tiny, 0) == -EINVAL && tiny[0] == 'x');
    assert(s.report(tiny, 1) == -EOVERFLOW && tiny[0] == 0);
    return 0;
}
