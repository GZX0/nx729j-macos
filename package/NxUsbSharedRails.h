// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J eUSB2 repeater VDD18 and its parent. A stable pair of PMIC
// selectors is diagnostic only. It cannot establish ownership of either
// rail, resolve a cmd-db alias or authorize a vote, PHY or VBUS operation.
#pragma once
#include "NxWcnSpmi.h"

namespace nx_usb {
struct SharedRails {
    enum : int32_t {
        Stable=2, Layout=-1, Channel=-2, TimedOut=-3, ReadError=-4,
        Type=-5, NotReady=-6, Unstable=-7, Range=-8, Mismatch=-9
    };
    int32_t state;
    uint32_t page; // Failed PPID, zero for success or invalid arbiter layout.
    const char *change; // Reason for Unstable only. No new observer transactions.
    uint32_t previousStatus; // Nonzero only on a STATUS transition.
    struct Rail {
        uint32_t kind, status, enable; // Last observed TYPE:SUBTYPE, STATUS and EN_CTL.
        uint32_t mv; // Only populated for a stable, matching pair. Not an ADC measurement.
        uint32_t requested, applied; // Repeatable VSET and VSET_VALID, including mismatches.
    } l15b, s6g;
};

// The caller owns the EE0 observer lock and complete mappings throughout.
// read follows br_read8 semantics. Retire the observer on TimedOut.
// NX729J DTS vreg_s6g_1p8 -> vdd-l15 -> vreg_l15b_1p8 -> vdd18.
// A17 DTBO14: periph-1cf-supply and the repeater both resolve to ldob15.
// BOOT.MXF.2.5.1 c60ac2f1 PmicLib: hw_module_type.h (FTS525_CTL and
// LDO_515_LV_N2000_100), pm_{smps,ldo}_driver.c (unified register map),
// pm_pwr_alg.c (VREG_READY, OCP, little-endian mV at VSET_VALID).
template<class Read>
[[nodiscard]] SharedRails readSharedRails(const br_arbiter &a, Read read) {
    using S = SharedRails;
    constexpr unsigned count=768, pages[]={0x6aa,0x1cf}, kinds[]={0x1c11,0x04ae};
    static_assert(nx_wcn::candidate[5]==pages[0] && nx_wcn::candidate[1]==pages[1]);
    S out{};
    const auto layout = [&] {
        return !a.ee && a.core && a.cnfg && a.core[0]==0x70000001 &&
               (a.core[BR_FEATURES/4] & BR_FEATURES_APIDS_MASK)==count;
    };
    out.state=S::Layout;
    if (!layout()) return out;
    struct Route { int id; uint32_t map, owner; } route[2]{};
    out.state=S::Channel;
    for (unsigned i=0;i<2;++i) {
        out.page=pages[i];
        bool local;
        auto &r=route[i];
        r.id=nx_wcn::observerId(a,count,pages[i],local);
        if (r.id<0) return out;
        r.map=a.core[BR_APID_MAP/4+r.id];
        r.owner=a.cnfg[BR_CNFG_OWNER/4+r.id];
        if (((r.map>>8)&0xfff)!=pages[i] || r.owner==UINT32_MAX || ((r.owner&7)==0)!=local) return out;
    }
    out.state=S::Unstable;
    const auto same = [&] {
        if (!layout()) { out.change="layout"; return false; }
        for (unsigned i=0;i<2;++i) {
            const auto &r=route[i];
            if (a.core[BR_APID_MAP/4+r.id]!=r.map || a.cnfg[BR_CNFG_OWNER/4+r.id]!=r.owner) {
                out.page=pages[i];
                out.change="route";
                return false;
            }
        }
        return true;
    };
    // Enclose both L15B samples between S6G samples. Never combine
    // observations from separate calls or retry an uncertain transaction.
    uint32_t selectors[2]{};
    for (unsigned pass=0;pass<4;++pass) {
        const unsigned i=(pass==0 || pass==3) ? 0 : 1;
        out.page=pages[i];
        auto &rail=i ? out.l15b : out.s6g;
        const auto byte = [&](uint8_t offset,uint8_t &value) {
            if (!same()) return false;
            const int rc=read(route[i].id,offset,&value);
            if (rc) { out.state=rc==1 ? S::TimedOut : S::ReadError; return false; }
            return same();
        };
        const auto identity = [&] {
            uint8_t type, sub;
            if (!byte(4,type) || !byte(5,sub)) return false;
            rail.kind=uint32_t(type)<<8 | sub;
            if (rail.kind==kinds[i]) return true;
            out.state=S::Type;
            return false;
        };
        const auto ready = [&] {
            uint8_t status, enable;
            if (!byte(8,status)) return false;
            const uint32_t previous=rail.status;
            rail.status=status;
            if ((status&0xe0)!=0x80) { out.state=S::NotReady; return false; }
            if (previous && previous!=status) {
                out.change="status";
                out.previousStatus=previous;
                return false;
            }
            if (!byte(0x46,enable)) return false;
            rail.enable=enable;
            if (enable!=0x80) out.state=S::NotReady;
            return enable==0x80;
        };
        if (!identity() || !ready()) return out;
        uint32_t pair=0;
        for (unsigned j=0;j<4;++j) {
            uint8_t value;
            if (!byte(0x40+j,value)) return out;
            pair|=uint32_t(value)<<(8*j);
        }
        if (!ready() || !identity()) return out;
        if (pass>=2 && pair!=selectors[i]) {
            const uint32_t delta=pair^selectors[i];
            out.change=(delta>>16)==0 ? "vset" : (delta&0xffff)==0 ? "valid" : "both";
            return out;
        }
        selectors[i]=pair;
    }
    for (unsigned i=0;i<2;++i) {
        out.page=pages[i];
        bool local;
        if (nx_wcn::observerId(a,count,pages[i],local)!=route[i].id) {
            out.change="route";
            return out;
        }
        if (!same()) return out;
    }
    for (unsigned i=0;i<2;++i) {
        auto &rail=i ? out.l15b : out.s6g;
        rail.requested=selectors[i]&0xffff;
        rail.applied=selectors[i]>>16;
    }
    // A17 regulator limits and Linux 6.18 qcom-rpmh-regulator.c:
    // FTS525 selectors above 1376 mV use 8 mV steps. Do not round
    // a WLAN vote or equate a regulator's initial value with its live one.
    for (unsigned i=0;i<2;++i) {
        out.page=pages[i];
        const auto &rail=i ? out.l15b : out.s6g;
        if (rail.requested!=rail.applied) { out.state=S::Mismatch; return out; }
        const auto mv=rail.applied;
        if (i ? mv!=1800 : (mv<1800 || mv>2000 || (mv&7))) { out.state=S::Range; return out; }
    }
    out.l15b.mv=out.l15b.applied;
    out.s6g.mv=out.s6g.applied;
    out.page=0;
    out.state=S::Stable;
    return out;
}
} // namespace nx_usb
