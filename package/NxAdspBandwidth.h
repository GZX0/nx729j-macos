// SPDX-License-Identifier: BSD-2-Clause-Patent
// ADSP/SCM active bandwidth model for a copied SM8550 cmd-db. No MMIO,
// RPMh payloads or implicit claims on resources held by other clients.
#pragma once
#include "NxAdspPlan.h"

namespace nx_adsp {
struct Bandwidth {
    enum Client : unsigned { Lpass = 1, Scm = 2, Both = Lpass | Scm };
    enum Result : int { Ok = 0, Invalid = -1, TooWide = -2, UnknownBaseline = -3 };
    // The local qcom_rpmh_active_request helper accepts at most four
    // commands. This limit says nothing about available hardware slots.
    static constexpr unsigned capacity = 4;
    static constexpr int maxVote = 0x3fff;
    struct Load { int x = -1, y = -1; };
    // Pre-keepalive aggregate of *other* clients, in BCM units. A known
    // idle client set must be supplied explicitly as {0, 0} per link.
    struct Baseline { Load link[LinkCount]; };
    struct Row {
        unsigned link, vcd, x, y, batch;
        bool commit;
    };
    Row row[LinkCount]{};
    unsigned count = 0, domains = 0, batches = 0, maxGroup = 0;
    unsigned commitMask = 0, endMask = 0; // bit i marks sorted row i

    // Layout of the requested peaks alone. Never preview a release.
    int preview(const Plan &plan, unsigned clients = Both, unsigned slots = capacity) {
        return calculate(plan, 0, clients, nullptr, slots);
    }

    // Offline only. The caller supplies externally established client sets.
    // Include the entire path of each changed client, retaining the other
    // client's peak. This cannot grant hardware admission.
    int transition(const Plan &plan, unsigned from, unsigned to, const Baseline &base,
                   unsigned slots = capacity) {
        return calculate(plan, from, to, &base, slots);
    }

private:
    static constexpr unsigned users(unsigned id) {
        return id == LP0 ? Lpass : id == SH0 || id == MC0 || id == ACV ? Both : Scm;
    }
    int calculate(const Plan &plan, unsigned from, unsigned to, const Baseline *base, unsigned slots) {
        *this = {};
        if (!slots || slots > capacity || ((from | to) & ~Both) || (!base && !to)) return Invalid;
        const unsigned changed = from ^ to;
        // Linux v6.18 bcm-voter.c:42-47,157-193,280-310 sorts by the
        // u8 label. MAX_VCD sizes a batch array, not a range of labels.
        // At most LinkCount groups exist, even with sparse labels.
        struct Group { unsigned id, size; } groups[LinkCount]{};
        unsigned groupCount = 0;
        Load loads[LinkCount];
        for (unsigned i = 0; i < LinkCount; ++i) {
            if (!(changed & users(i))) continue;
            const auto &info = plan.link[i];
            const int mask = i == ACV ? 8 : i == SH1 ? 1 : 0;
            if (info.vcd < 0 || info.vcd > UINT8_MAX || info.y <= 0 ||
                info.y > maxVote || (mask && info.y != mask)) return Invalid;
            const unsigned id = unsigned(info.vcd);
            // VCD is an opaque u8 sort label. The actual board has LP0
            // and ACV in domains 10 and 12. Simulate their handover only
            // if the parser accepted the record layout and unique address.
            // The board inventory can also validate the two sparse
            // labels together after checking all three packet layouts.
            using Check = nx_wcn::BcmCheck;
            const auto expected = id < nx_wcn::onlineVcdLimit ? Check::Ok : Check::PreviewOnly;
            if (base && plan.check[i] != expected &&
                !(expected == Check::PreviewOnly && plan.check[i] == Check::Ok && plan.boardDomains()))
                return Invalid;
            unsigned at = 0;
            while (at < groupCount && groups[at].id < id) ++at;
            if (at == groupCount || groups[at].id != id) {
                for (unsigned j = groupCount; j > at; --j) groups[j] = groups[j - 1];
                groups[at] = {id, 0};
                ++groupCount;
            }
            if (++groups[at].size > slots) return TooWide;
            Load load = base ? base->link[i] : Load{0, 0};
            if (load.x < -1 || load.y < -1 || load.x > maxVote || load.y > maxVote) return Invalid;
            if (load.x == -1 || load.y == -1) return UnknownBaseline;
            if (mask && (load.x || (load.y && load.y != mask))) return Invalid;

            // Both paths request (avg=0, peak=UINT_MAX). On a shared node
            // the largest client peak is info.y even if both are active.
            // Linux v6.18 bcm-voter.c:61-125 applies keepalive only when
            // the entire active aggregate is zero.
            if ((to & users(i)) && load.y < info.y) load.y = info.y;
            if (!load.x && !load.y && (i == SH0 || i == MC0 || i == SN0)) load = {1, 1};
            loads[i] = load;
        }

        // As in bcm-voter.c:tcs_list_gen and rpmh.c:rpmh_write_batch,
        // order by increasing VCD, keeping equal-domain entries together.
        // Pre-counting avoids splitting a domain or emitting an empty batch.
        unsigned used = 0;
        for (unsigned g = 0; g < groupCount; ++g) {
            const unsigned vcd = groups[g].id, n = groups[g].size;
            if (used + n > slots) {
                endMask |= 1u << (count - 1);
                used = 0;
            }
            if (!used) ++batches;
            used += n;
            ++domains;
            if (n > maxGroup) maxGroup = n;
            for (unsigned i = 0; i < LinkCount; ++i) {
                if (!(changed & users(i)) || unsigned(plan.link[i].vcd) != vcd) continue;
                row[count++] = {i, vcd, unsigned(loads[i].x), unsigned(loads[i].y), batches - 1, false};
            }
            row[count - 1].commit = true;
            commitMask |= 1u << (count - 1);
        }
        if (count) endMask |= 1u << (count - 1);
        return Ok;
    }
};

// A *single* proposed transition of the AP's active requests. These
// baselines are the other users of the same DRV, not the physical voltage
// or the contents of a previously used TCS. No sleep/wake requests here.
// Linux clk-rpmh.c ORs the regular and active-only XO users. rpmhpd.c
// takes the maximum active corner, so handover must retain peer floors.
struct ProxyChange {
    struct Peers {
        int xo = -1, xoActiveOnly = -1; // 0 or 3, already aggregated per clock
        int lcx = -1, lmx = -1;        // ARC indices, not microvolts
        Bandwidth::Baseline traffic{};
    };
    struct State {
        unsigned paths;
        bool proxy; // independently held through PAS, released on handover
    };
    struct Levels { int xo = -1, lcx = -1, lmx = -1; };
    Levels before{}, after{};
    unsigned changed = 0; // XO, LCX, LMX in bits 0..2
    Bandwidth bandwidth{};

    // A failed calculation must leave no partial release or stale batch.
    int transition(const Plan &p, State from, State to, const Peers &other,
                   unsigned slots = Bandwidth::capacity) {
        *this = {};
        if ((from.paths | to.paths) & ~Bandwidth::Both) return Bandwidth::Invalid;
        Levels old{}, next{};
        if (from.proxy != to.proxy) {
            if (p.xo != Plan::xoOn) return Bandwidth::Invalid;
            for (int limit : p.maximum)
                if (limit < 1 || limit >= int(QCOM_RPMH_MAX_LEVELS)) return Bandwidth::Invalid;
            auto validClock = [](int v) { return v == -1 || !v || v == Plan::xoOn; };
            if (!validClock(other.xo) || !validClock(other.xoActiveOnly) ||
                other.lcx < -1 || other.lmx < -1 ||
                other.lcx > p.maximum[0] || other.lmx > p.maximum[1]) return Bandwidth::Invalid;
            if (other.xo < 0 || other.xoActiveOnly < 0 || other.lcx < 0 || other.lmx < 0)
                return Bandwidth::UnknownBaseline;
            // The mainline proxy requests the highest validated indices.
            // No change is needed on a rail already at this level.
            const Levels floor{other.xo | other.xoActiveOnly, other.lcx, other.lmx};
            const Levels full{p.xo, p.maximum[0], p.maximum[1]};
            old = from.proxy ? full : floor;
            next = to.proxy ? full : floor;
        }
        const int rc = bandwidth.transition(p, from.paths, to.paths, other.traffic, slots);
        if (rc) return rc;
        before = old;
        after = next;
        changed = unsigned(old.xo != next.xo) | (unsigned(old.lcx != next.lcx) << 1) |
                  (unsigned(old.lmx != next.lmx) << 2);
        return Bandwidth::Ok;
    }
};
} // namespace nx_adsp
