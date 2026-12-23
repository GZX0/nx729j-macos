// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stddef.h>
#include <stdint.h>
#include "SmmuTakeover.h"

// Synthetic MMIO only. Return the first failing line even under NDEBUG.
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)
static uint32_t regs[0xd0000 / 4];
int main()
{
    unsigned writes = 0;
    bool unexpected = false;
    auto reset = [&] {
        for (auto &v : regs) v = 0;
        regs[0x20/4] = 0x40000080;
        regs[0x24/4] = 0x60000046;
        regs[0x28/4] = 0x5111;
        regs[0x808/4] = 0x80000060;
        regs[0xc08/4] = 2;
        regs[(128+2)*1024] = 1;
        writes = 0;
        unexpected = false;
    };
    auto read = [](unsigned a) { return regs[a/4]; };
    auto plan = [&] { return planUfsSmmu(0x60, 0x8cb5e9000ULL, 0x22000, read, 1); };
    auto write = [&](unsigned a, uint32_t v) {
        if (a != (128+68)*4096 && a != 0x1000+4*68 && a != 0x1800+4*68 && a != 0xc08)
            unexpected = true;
        if (a == 0xc08 && (writes != 3 || v != 68)) unexpected = true;
        regs[a/4] = v;
        ++writes;
    };
    reset();
    CHECK(planUfsSmmu(0x60, 0x80000000, 4096, read).error);
    // A second stream using the old bank must keep its original context.
    regs[0x80c/4] = 0x80000061;
    regs[0xc0c/4] = 2;
    auto p = plan();
    CHECK(!p.error && p.nx729jHandoff && p.move && !p.reuse && p.slot == 2 && p.bank == 68);
    CHECK(!configureUfsSmmu(p, 0x60, read, write));
    CHECK(writes == 4 && !unexpected && read(0xc08) == 68 && read(0xc0c) == 2);
    CHECK(read((128+2)*4096) == 1 && plan().reuse);
    reset();
    regs[0x80c/4] = 0x80000070; regs[0xc0c/4] = 68;
    CHECK(!plan().error && plan().bank == 67);
    reset();
    regs[0x80c/4] = 0x80000060;
    CHECK(plan().error);
    reset();
    regs[0x808/4] = 0x80010060;
    CHECK(plan().error);
    reset();
    regs[0xc08/4] = 3;
    CHECK(plan().error);
    reset();
    regs[0xc08/4] = 0x10002;
    CHECK(plan().error);
    reset();
    regs[0x808/4] = 0x80001401;
    CHECK(planUfsSmmu(0x1401, 0x80000000, 4096, read, 1).error);
    reset();
    for (unsigned i = 61; i <= 68; ++i) regs[(128+i)*1024] = 1;
    CHECK(plan().error);
    reset();
    p = plan();
    regs[0xc08/4] = 3;
    CHECK(configureUfsSmmu(p, 0x60, read, write) && !writes);
    reset();
    CHECK(configureUfsSmmu(plan(), 0x60, read, [](unsigned, uint32_t) {}));
    CHECK(read(0xc08) == 2);
    return 0;
}
