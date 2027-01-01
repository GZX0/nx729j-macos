// SPDX-License-Identifier: BSD-2-Clause-Patent
// Restart only the parked NX729J USB2 xHC that owns this isolated ring.
// No port register writes, no switching PRTCAP, clocks, PHY, or supplies.
// Section 4.2 of xHCI 1.2, and Linux drivers/usb/host/xhci.c xhci_reset.
#pragma once
#include "NxXhci.h"

namespace nx_usb::xhci::replug {
enum Stage : unsigned { None, Header, Halted, Ring, Connector, Matched, Reset, NotReady, Empty, Complete };
struct Evidence {
    uint32_t hc[6]{};
    Caps c{};
    uint32_t portsc=0,cr=0,er=0,status=0;
    bool sameController(const Evidence &v) const {
        for (unsigned i=0;i<6;++i) if (hc[i]!=v.hc[i]) return false;
        const auto &b=v.c;
        return c.op==b.op && c.usb2==b.usb2 && c.usb3==b.usb3 && c.ports==b.ports &&
            c.door==b.door && c.runtime==b.runtime && c.stride==b.stride && c.pads==b.pads &&
            c.hsSlot==b.hsSlot && c.ssSlot==b.ssSlot && c.usb2Speeds==b.usb2Speeds && c.speeds==b.speeds;
    }
    bool matches(const Evidence &v) const {
        return c.op && sameController(v) && portsc==v.portsc && cr==v.cr &&
            er==v.er && status==v.status;
    }
};
struct Result {
    Stage stage=None;
    unsigned offset=0, attempts=0, polls=0;
};

// A check never writes. A reset can only be issued once and only from
// the identical stopped ring after the second attachment/power check.
// The board owns the lock across this whole exchange. read() checks the
// aperture, current SoC power, role and attachment before register access.
template<class Board> class ResetHost {
    Board &hw;
    Result &r;
    const unsigned op;
    bool word(unsigned reg,uint32_t &v) {
        r.offset=reg;
        return region(reg,4) && hw.loadHalted(reg,v) && v!=UINT32_MAX;
    }
    bool same(unsigned reg,uint32_t mask,uint32_t value) {
        uint32_t v=0;
        return word(reg,v) && (v&mask)==value;
    }
    bool header(Evidence &v) {
        static constexpr unsigned offsets[]={0,4,8,16,20,24};
        for (unsigned j=0;j<6;++j) if (!word(offsets[j],v.hc[j])) return false;
        return identify([&](unsigned a,uint32_t &x) {return word(a,x);},v.c) &&
            v.c.op==op && v.c.usb2 && (v.hc[0]&255)==op && (v.hc[1]&255)>=5 && v.c.pads<=17;
    }
    bool stopped(Evidence &v) {
        // EINT and PCD may be pending after the last port interrupt.
        return same(op,~0u,0) && word(op+4,v.status) && (v.status&~0x18u)==1 &&
            same(op+8,1,1) && same(v.c.ir(),~1u,0);
    }
    bool ring(Evidence &v,bool empty) {
        const auto ir=v.c.ir();
        if (!same(op+0x38,~0u,empty?0u:5u) ||
            !same(op+0x30,~0u,empty?0u:iova(dcbaa)) || !same(op+0x34,~0u,0) ||
            !same(ir+8,~0u,empty?0u:1u) || !same(ir+16,~0u,empty?0u:iova(erst)) ||
            !same(ir+20,~0u,0) || !same(op+0x1c,~0u,0) || !same(ir+28,~0u,0) ||
            !word(op+0x18,v.cr) || !word(ir+24,v.er)) return false;
        // CRCR can be read-as-zero, RCS is the only flag tolerated.
        if (empty) return !(v.cr&~1u) && !v.er;
        if ((v.cr&~1u) && (v.cr&~1u)!=iova(commands)) return false;
        return !(v.er&7) && v.er>=iova(events) && v.er<iova(events+16*ringSize);
    }
    bool capture(Evidence &v,bool changed) {
        v={};
        r.stage=Header;
        if (!hw.resumeLease() || !header(v)) return false;
        r.stage=Halted;
        if (!stopped(v)) return false;
        r.stage=Ring;
        if (!ring(v,false)) return false;
        r.stage=Connector;
        if (!word(v.c.port(v.c.usb2),v.portsc)) return false;
        // CCS, PP, no PR/WPR, no overcurrent or configuration error.
        // If the prior configuration wasn't released, also require CSC.
        if ((v.portsc&0x80900219u)!=0x201 || (changed && !(v.portsc&(1u<<17)))) return false;
        return same(op,~0u,0) && same(op+4,~0u,v.status) && hw.resumeLease();
    }
public:
    ResetHost(Board &b,Result &result,unsigned offset):hw(b),r(result),op(offset) {}
    ResetHost(const ResetHost &)=delete;
    bool check(Evidence &v,bool changed) {
        if (r.stage!=None || r.attempts || !op || !capture(v,changed)) return false;
        Evidence next{};
        if (!capture(next,changed) || !v.matches(next)) return false;
        r.stage=Matched;
        return true;
    }
    bool run(const Evidence &before,bool changed) {
        Evidence v{};
        if (!check(v,changed) || !before.matches(v) || !hw.resumeLease()) return false;
        r.stage=Reset; r.offset=op;
        const auto since=hw.nowMs();
        r.attempts=1;
        if (!hw.resetHalted(op)) return false;
        hw.fence();
        hw.delayUs(1000);
        // Access only USBCMD while HCRST is asserted, then only USBSTS
        // until CNR clears. A timed-out command permanently retires the
        // mapping, even if the device later finishes resetting.
        auto last=since;
        for (unsigned n=0;;++n) {
            const auto now=hw.nowMs();
            if (now<last || now-since>=200 || n>=2000) return false;
            last=now; ++r.polls;
            uint32_t x=0;
            if (r.stage==Reset) {
                if (!word(op,x) || (x&~2u)) return false;
                if (!x) r.stage=NotReady;
            }
            if (r.stage==NotReady) {
                if (!word(op+4,x) || (x&~0x819u)) return false;
                if (!(x&0x800u)) {
                    if (!(x&1)) return false;
                    break;
                }
            }
            hw.delayUs(100);
        }
        hw.fence();
        r.stage=Empty;
        Evidence clean{};
        if (!header(clean) || !clean.sameController(v) || !stopped(clean) ||
            !ring(clean,true) || !hw.resumeLease()) return false;
        const auto now=hw.nowMs();
        if (now<last || now-since>=200) return false;
        r.stage=Complete;
        return true;
    }
};
} // namespace nx_usb::xhci::replug
