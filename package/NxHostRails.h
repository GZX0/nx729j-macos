// SPDX-License-Identifier: BSD-2-Clause-Patent
// Live NX729J eUSB2 warm-handoff check. Never votes on shared supplies.
#pragma once
#include "NxUsbSense.h"

namespace nx_usb { namespace hostrails {
// KFCheems fcd37871 sm8550-nubia-nx729j.dts:425,936-939,1163-1166.
// A17 DTBO14 fragment 13 ties ldob5/15 to PPID 1c5/1cf. The USB2
// PHY uses L1E/L3E. The same DTBO OCP table maps L3F to 0x5c3.
// It is an NLDO515 (pm8550ve, SID 5) on QMP. Only an explicit combo
// operation may require or read this additional supply.
enum : unsigned { S6G, L15B, L1E, L3E, L5B, Count, L3F=Count, ComboCount };
constexpr unsigned pages[ComboCount] = {0x6aa, 0x1cf, 0x4c1, 0x4c3, 0x1c5, 0x5c3};
static_assert(pages[S6G] == nx_wcn::candidate[5] && pages[L15B] == nx_wcn::candidate[1] &&
              pages[L1E] == nx_wcn::candidate[6] && pages[L3E] == nx_wcn::candidate[7]);

struct Report {
    enum : int {
        Stable = 2, Layout = -1, Channel = -2, TimedOut = -3, ReadError = -4,
        Type = -5, NotReady = -6, Unstable = -7, Range = -8, Mismatch = -9
    };
    int state;
    unsigned page; // PPID of the first failure, zero on success or bad layout.
    struct Rail {
        unsigned kind, status, enable, requested, applied;
        // STATUS samples packed earliest first. Selectors are in mV,
        // published after both passes agree. No ADC measurement or lease.
    } rail[ComboCount];
    bool verifiedStep; // Non-integral WLAN request confirmed by independent byte reads.
    bool ready() const { return state == Stable && !page; }
};

constexpr bool kindMatches(unsigned i, unsigned kind) {
    if (i == S6G) return kind == 0x1c11;
    if (i == L15B) return kind == 0x04ae;
    if (i == L1E || i == L3E || i == L3F) return kind == 0x04ad;
    // PM8550 ldo5 is PLDO MV. BOOT.MXF.2.5.1 c60ac2f1 PmicLib
    // hw_module_type.h: unified non-vibrator 500/510/512/515 only.
    const unsigned sub = kind & 0xff;
    return i == L5B && (kind >> 8) == 4 &&
           ((sub >= 99 && sub <= 102) || (sub >= 122 && sub <= 125) ||
            (sub >= 144 && sub <= 147) || sub == 179);
}

constexpr bool inRange(unsigned i, unsigned mv) {
    // A17 allows 880..912 mV on L1E (896 observed with WLAN).
    // Linux 6.18 qcom-rpmh-regulator.c: NLDO515, PLDO and FTS525
    // at these voltages all use 8 mV steps.
    if (mv & 7) return false;
    switch (i) {
        case S6G: return mv >= 1800 && mv <= 2000;
        case L15B: return mv == 1800;
        case L1E: case L3F: return mv >= 880 && mv <= 912;
        case L3E: return mv == 1200;
        case L5B: return mv == 3104;
        default: return false;
    }
}

// WifiProbe.cpp requests 1860 mV for smpg6. This is between two
// representable FTS525 settings. PmicLib pm_pwr_volt_level_status_alg
// uses VSET_VALID when VREG_READY is set. Limit the interpretation to
// this exact request on this buck. Never round a read or change a vote.
// The child L15B must independently report exactly 1800/1800.
constexpr bool wlanStep(unsigned request,unsigned applied) {
    return request==1860 && (applied==1856 || applied==1864);
}

// Resolve all selected PPIDs in a single pass through the uncached APID
// table. Preserve observerId's one-local-owner preference and ambiguous
// duplicate rejection. Do not reuse a selection across observations.
template<unsigned N>
inline bool select(const br_arbiter &a,sense_detail::Channel (&out)[N],unsigned &page) {
    static_assert(N==Count || N==ComboCount);
    struct Hits { int any=-1, local=-1; } hit[N]{};
    for (unsigned id=0;id<sense_detail::count;++id) {
        const uint32_t map=a.core[BR_APID_MAP/4+id];
        const unsigned ppid=(map>>8)&0xfff;
        for (unsigned i=0;i<N;++i) if (ppid==pages[i]) {
            auto &h=hit[i];
            h.any=h.any==-1?int(id):-2;
            if ((a.cnfg[BR_CNFG_OWNER/4+id]&7)==a.ee)
                h.local=h.local==-1?int(id):-2;
            break;
        }
    }
    for (unsigned i=0;i<N;++i) {
        auto &r=out[i];
        page=pages[i];
        r.apid=hit[i].local==-1?hit[i].any:hit[i].local;
        if (r.apid<0) return false;
        r.map=a.core[BR_APID_MAP/4+r.apid];
        r.owner=a.cnfg[BR_CNFG_OWNER/4+r.apid];
        if (r.owner==UINT32_MAX || ((r.map>>8)&0xfff)!=page ||
            bool(hit[i].local>=0)!=((r.owner&7)==a.ee)) return false;
    }
    return true;
}

// The caller holds ObserverGuard and live mappings throughout. A timeout
// retires the observer in the caller. No retries and no input from caches.
// Success only covers this sample. Recheck at each new handoff.
template<bool packed=false,bool combo=false,class Read>
[[nodiscard]] Report inspect(const br_arbiter &arb, Read read) {
    constexpr unsigned N=combo ? ComboCount : Count;
    Report out{};
    out.state = Report::Layout;
    if (!sense_detail::layout(arb)) return out;
    sense_detail::Channel route[N]{};
    out.state = Report::Channel;
    if (!select(arb,route,out.page)) return out;
    out.state = Report::Unstable;
    const auto stable = [&] {
        if (!sense_detail::layout(arb)) return false;
        for (unsigned i = 0; i < N; ++i) {
            if (route[i].valid(arb)) continue;
            out.page = pages[i];
            return false;
        }
        return true;
    };
    // Read in reverse on the return leg so both L15B passes lie between
    // the first and last observations of its parent S6G.
    uint32_t pairs[N]{};
    for (unsigned pass = 0; pass < 2 * N; ++pass) {
        const bool second = pass >= N;
        const unsigned i = second ? 2 * N - 1 - pass : pass;
        out.page = pages[i];
        auto &rail = out.rail[i];
        // SPMI v7 EXT_READL returns low-address bytes first. TYPE and
        // SUBTYPE are contiguous. So are VSET and VSET_VALID. Keep the
        // two single-byte STATUS/EN_CTL brackets on *each* pass. The
        // byte path is also the independent software regression oracle.
        const auto group = [&](uint8_t offset,unsigned width,uint32_t &v) {
            v=0;
            for (unsigned j=0;j<(packed?1u:width);++j) {
                if (!stable()) return false;
                int rc;
                if constexpr (packed) {
                    rc=read(route[i].apid,offset,width,&v);
                } else {
                    uint8_t octet=0;
                    rc=read(route[i].apid,uint8_t(offset+j),&octet);
                    v|=uint32_t(octet)<<(8*j);
                }
                if (rc) {
                    out.state = rc == 1 ? Report::TimedOut : Report::ReadError;
                    return false;
                }
                if (!stable()) return false;
            }
            return width==4 || !(v>>(width*8));
        };
        const auto identity = [&] {
            uint32_t id;
            if (!group(4,2,id)) return false;
            const unsigned kind=((id&255)<<8)|(id>>8);
            if (rail.kind && rail.kind != kind) return false;
            rail.kind = kind;
            if (kindMatches(i, kind)) return true;
            out.state = Report::Type;
            return false;
        };
        // PmicLib pm_pwr_alg.c:568,720,934. Require VREG_READY,
        // no OCP latch or unknown high flag, and software enable.
        const auto enabled = [&](unsigned slot) {
            uint32_t status, enable;
            if (!group(8,1,status)) return false;
            rail.status |= unsigned(status) << (slot * 8);
            if ((status & 0xe0) != 0x80) { out.state = Report::NotReady; return false; }
            // FTS525 STATUS oscillates 87/8f in normal operation.
            // Preserve the raw samples, allow only this low-bit variation
            // on the buck and still require matching valid selectors.
            const unsigned delta = (rail.status & 0xff) ^ status;
            if (delta && !(i == S6G && delta == 8 && (status & ~8u) == 0x87)) return false;
            if (!group(0x46,1,enable)) return false;
            rail.enable = enable;
            if (enable != 0x80) out.state = Report::NotReady;
            return enable == 0x80;
        };
        if (!identity() || !enabled(second ? 2 : 0)) return out;
        uint32_t pair = 0;
        if (!group(0x40,4,pair)) return out;
        if constexpr (packed) {
            // Only the rare non-integral S6G vote gets four additional
            // transactions. Read each byte inside the second STATUS bracket.
            if (second && i==S6G && wlanStep(pair&0xffff,pair>>16)) {
                for (unsigned byte=0;byte<4;++byte) {
                    uint32_t value;
                    if (!group(uint8_t(0x40+byte),1,value) ||
                        value!=((pair>>(8*byte))&255)) return out;
                }
            }
        }
        if (!enabled(second ? 3 : 1) || !identity() || (second && pair != pairs[i])) return out;
        pairs[i] = pair;
    }
    sense_detail::Channel end[N]{};
    if (!select(arb,end,out.page)) return out;
    for (unsigned i=0;i<N;++i) {
        out.page=pages[i];
        if (route[i].apid!=end[i].apid || route[i].map!=end[i].map ||
            route[i].owner!=end[i].owner || !stable()) return out;
    }
    // Publish all pairs only after the reverse pass and route check.
    // A mismatch on the parent must not hide later rails from diagnosis.
    for (unsigned i = 0; i < N; ++i) {
        out.rail[i].requested = pairs[i] & 0xffff;
        out.rail[i].applied = pairs[i] >> 16;
    }
    for (unsigned i = 0; i < N; ++i) {
        out.page = pages[i];
        const auto &rail = out.rail[i];
        if (rail.requested != rail.applied) {
            const unsigned flags=rail.status&0xf7f7f7f7u;
            if (i!=S6G || flags!=0x87878787 ||
                !wlanStep(rail.requested,rail.applied)) {
                out.state = Report::Mismatch;
                return out;
            }
            out.verifiedStep=true;
        }
        if (!inRange(i, rail.applied)) { out.state = Report::Range; return out; }
    }
    out.page = 0;
    out.state = Report::Stable;
    return out;
}
}} // namespace nx_usb::hostrails
