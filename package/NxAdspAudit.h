// SPDX-License-Identifier: BSD-2-Clause-Patent
// Observe three GIC lines already mapped by ArmCpu. A quiescent line
// is not a reservation and does not establish the PDC6 configuration.
#pragma once
#include "NxAdspWatchdog.h"
#include "NxWcnDrv2.h"

namespace nx_adsp {
struct IrqSurvey {
    enum : unsigned { Registered=1, Enabled=2, Pending=4, Active=8, Edge=16, Group1=32, Boot=64 };
    static constexpr uint32_t ids[] = {37, 261, Pdc6::intid};
    uint32_t flags[3]{};
    uint64_t routes[3]{};
    bool valid = false;

    template<class Read> bool scan(Read read) {
        *this = {};
        for (unsigned i = 0; i < 3; ++i) {
            if (read(ids[i], &flags[i], &routes[i]) || (flags[i] & ~127u) || routes[i] == UINT64_MAX)
                return false;
        }
        valid = true;
        return true;
    }
    bool same(const IrqSurvey &other) const {
        if (!valid || !other.valid) return false;
        for (unsigned i = 0; i < 3; ++i)
            if (flags[i] != other.flags[i] || routes[i] != other.routes[i]) return false;
        return true;
    }
    // One bit per line, in ids[] order. IGROUPR can read as zero when
    // the non-secure kernel cannot determine the interrupt's ownership.
    unsigned conflict() const {
        unsigned bits = 0;
        for (unsigned i = 0; i < 3; ++i)
            if (flags[i] & (Registered|Enabled|Pending|Active)) bits |= 1u << i;
        return bits;
    }
    unsigned unknown() const {
        if (!valid) return 7;
        unsigned bits = 0;
        for (unsigned i = 0; i < 3; ++i) if (!(flags[i] & Group1)) bits |= 1u << i;
        return bits;
    }
    bool clear() const { return valid && !unknown() && !conflict(); }
    // While attaching the driver, retain the same admission conditions
    // for unclaimed lines. A reserved parent must stay disabled until
    // explicitly released, with no active or pending IRQ in either case.
    bool matches(unsigned attached, unsigned masked = 0) const {
        if (!valid || unknown() || (attached & ~7u) || (masked & ~attached)) return false;
        for (unsigned i = 0; i < 3; ++i) {
            if (!(attached & (1u << i))) {
                if (flags[i] & (Registered | Enabled | Pending | Active)) return false;
                continue;
            }
            const unsigned expected = Group1 | Boot | Registered | (i == 2 ? unsigned(Edge) : 0u) |
                                      (masked & (1u << i) ? 0u : unsigned(Enabled));
            if (flags[i] != expected) return false;
        }
        return true;
    }
    template<class Read> static bool available(Read read) {
        IrqSurvey s{};
        return s.scan(read) && s.clear();
    }
};
} // namespace nx_adsp
