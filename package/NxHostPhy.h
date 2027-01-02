// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J warm USB handoff. USB2 unless explicitly given a live PIPE. See SM8550 gcc, tcsrcc and sm8550.dtsi,
// phy-snps-eusb2.c, dwc3 core.c (__dwc3_set_mode), dwc3-qcom.c and
// UniXNU QcomDwc3.cpp. No VBUS, QMP, retimer, port power or DMA writes.
#pragma once
#include "NxUsbHandoff.h"
#include "NxHostPath.h"
#include "NxPipe.h"
#include "NxOtgContact.h"
#include "NxDisplayUsb.h"

namespace nx_usb::hostphy {
enum Stage : unsigned { Initial, Connection, Handoff, Clocks, Repeater, Reset, Analog,
                        Utmi, Role, Controller, Ready };
enum Error : unsigned { Ok, Lease, Power, Stale, Busy, Access, Verify, Timeout, RepeaterError };
struct Report {
    Stage stage=Initial;
    Error error=Ok;
    bool touched=false;
    uint64_t pa=0;
    uint32_t value=0, writes=0;
    int repeater=0;
    detail::DisplayClock display{};
    bool ready() const { return stage==Ready && !error; }
};

// Single-use transaction. The audit below cannot reach a store. For the
// conversion require exclusive access, a restricted SID, no display/USB
// owner, platform sleep disabled, and the live PMIC interlock. Rely only
// on an already powered handoff, with repeated live rail and clock checks
// on a short deadline. No new RPMh vote or guarantee across power loss.
// Every platform store serializes with revocation and has a device barrier.
// Any failure after a possible write retains the domain and allocations.
template<class Bus>
class Transition {
    static constexpr uint64_t base=0x0a600000, dwc=base+0xc000, qs=base+0xf8800;
    static constexpr uint64_t phy=0x088e3000, gcc=0x100000, bcr=gcc+0x12000;
    Bus &hw;
    bool auditOnly=false,sourceHid=false,screenHid=false,dataHid=false;
    bool inheritedPipe=false, allowIndependent=false;
    uint64_t generation, since=0, last=0;
    Report out{};
    nx_ucsi::View insertion{};
    nx_qmp::Contact pins{};
    uint32_t master=0, mock=0, version=0, xhciCap=0;

    bool fail(Error e) {
        if (!out.error) out.error=e;
        return false;
    }
    bool live() {
        if (out.error) return false;
        if (!generation || (!auditOnly && !hw.phyHeld(generation))) return fail(Lease);
        if (!hw.powerHeld(generation)) return fail(Power);
        const auto now=hw.nowMs();
        if (now<last || now-since>=1000 || (insertion.generation && !insertion.fresh(now)))
            return fail(Stale);
        last=now;
        return true;
    }
    bool contact(bool sourceAudit=false,bool displayAudit=false,bool aux=false) {
        nx_host_path::Evidence a{},b{};
        nx_port_live::Status cc{};
        uint64_t begin=0,end=0;
        if (!live() || !hw.evidence(a,begin) || begin<last || a.pending ||
            !a.port.fresh(begin) || !hw.contact(cc) || !hw.evidence(b,end) ||
            end<begin || !live() || end>last) return fail(Stale);
        // A dock may retain its pin D assignment with HDMI unplugged.
        // Only the wired D+/D- pair is in scope. The display is idle.
        const auto &p=b.port;
        if (inheritedPipe) {
            if (sourceHid || screenHid || dataHid || sourceAudit || displayAudit ||
                !nx_pipe::contact(a,cc,b,last)) return fail(Stale);
        } else if (dataHid) {
            if (auditOnly || sourceHid || screenHid || sourceAudit || displayAudit ||
                !nx_display_usb::dataContact(a,cc,b,last)) return fail(Stale);
        } else if (screenHid) {
            if (auditOnly || sourceHid || sourceAudit || displayAudit ||
                !nx_display_usb::inputContact(a,cc,b,last)) return fail(Stale);
        } else if (displayAudit) {
            if (!auditOnly || sourceAudit || sourceHid ||
                !nx_display_usb::contact(a,cc,b,last,aux)) return fail(Stale);
        } else if (sourceAudit || sourceHid) {
            if ((sourceAudit!=auditOnly) || !nx_otg::sourceContact(a,cc,b,last)) return fail(Stale);
        } else if (!nx_qmp::idlePoweredUsb2(b.alt,b.pan,p,last) ||
                   !nx_host_path::assess(a,cc,b,last).usb2) return fail(Stale);
        const auto t=cc.contact();
        if (insertion.generation) {
            if (insertion.generation!=p.generation || insertion.status!=p.status ||
                insertion.version!=p.version || insertion.sampled!=p.sampled ||
                pins.misc!=t.misc || pins.sink!=t.sink || pins.src!=t.src ||
                !nx_display_usb::sameSm(pins.sm,t.sm,displayAudit || screenHid || dataHid))
                return fail(Stale);
        } else {
            insertion=p;
            pins=t;
        }
        return true;
    }
    bool read(uint64_t pa,uint32_t &v) {
        if (!live()) return false;
        out.pa=pa;
        out.value=UINT32_MAX;
        if (!hw.readPhysical(pa,v) || v==UINT32_MAX) return fail(Access);
        out.value=v;
        return live();
    }
    bool expect(uint64_t pa,uint32_t mask,uint32_t bits) {
        uint32_t v;
        return read(pa,v) && ((v&mask)==bits || fail(Verify));
    }
    bool write(uint64_t pa,uint32_t mask,uint32_t bits) {
        if (auditOnly) return fail(Lease);
        uint32_t v;
        if (!read(pa,v) || !live()) return false;
        out.touched=true;
        ++out.writes;
        if (!(pa==bcr ? hw.updateGcc(pa,mask&~bits,bits) :
                        hw.writeHost(pa,(v&~mask)|bits))) return fail(Access);
        return expect(pa,mask,bits);
    }
    bool clocks(bool initial) {
        // Keep the bootloader's active, rated roots. No parent change,
        // collapse, forced branch, vote or core BCR on a warm handoff.
        nx_usb::Report r{};
        auto load=[&](uint64_t pa,uint32_t &v){ return read(pa,v); };
        if (nx_usb::detail::clocks(load,r,nullptr,out.display.independent()?&out.display:nullptr)) return fail(Power);
        uint32_t m,u,div;
        if (!expect(gcc+0x3902c,1,0) || !read(gcc+0x39030,m)) return false;
        // gcc-sm8550.c, ftbl_gcc_usb30_prim_master_clk_src: GPLL0
        // 600 MHz / 2.5, / 3, / 4.5 or GPLL0-even / 4.5, 19.2 MHz XO.
        // 0 and 1 are both 1:1 on the HID divider.
        const unsigned root=m&0x371f;
        if (root!=0x104 && root!=0x105 && root!=0x108 && root!=0x608) return fail(Power);
        if (!initial && master!=m) return fail(Stale);
        // sm8550.dtsi assigns 19.2 MHz to MOCK_UTMI. The 19.2 MHz
        // bi_tcxo_div2 root feeds a separate, read-only GCC post-divider
        // (gcc-sm8550.c, clk_regmap_div_ro_ops, divisor = [3:0] + 1).
        // Bracket the root sample at each handoff. Never program the divider.
        if (!read(gcc+0x3905c,div)) return false;
        if (div&15u) return fail(initial ? Power : Stale);
        if (!expect(gcc+0x39044,1,0) || !read(gcc+0x39048,u)) return false;
        if (u&0x371e) return fail(Power);
        if (!initial && mock!=u) return fail(Stale);
        if (!expect(gcc+0x39044,1,0) || !read(gcc+0x3905c,div)) return false;
        if (div&15u) return fail(Stale);
        master=m; mock=u;
        return true;
    }
    bool handoff() {
        auto load=[&](uint64_t pa,uint32_t &v){ return read(pa,v); };
        nx_usb::detail::ClockFault first{};
        const auto r=nx_usb::sample(load,auditOnly ? &first : nullptr,allowIndependent?&out.display:nullptr);
        if (auditOnly && (r.state==nx_usb::ClocksUnavailable || r.state==nx_usb::Unstable) && first.pa) {
            out.pa=first.pa; out.value=first.value;
            return fail(Power);
        }
        // DEVCTRLHLT, RX FIFO empty, idle, no save/restore or DCNRD.
        if (r.state!=nx_usb::Halted || r.id!=0x33313130 || r.hw!=0x4020400a ||
            (r.dev&0xc0000000) || (r.status&0x23c20000)!=0xc20000) return fail(Busy);
        uint32_t hs;
        if (!expect(dwc+0x118,0xf3,0) || !expect(dwc+0x40c,UINT32_MAX,0) ||
            !expect(dwc+0x200,(1u<<31)|(1u<<17)|(1u<<4),0) ||
            !expect(qs+8,UINT32_MAX,out.display.independent()?13:4) || !expect(qs+0x30,UINT32_MAX,0) ||
            !read(qs+0x10,hs) || (hs&~(1u<<28)) || !read(dwc+0x1a0,version))
            return fail(Busy);
        if (inheritedPipe && (((r.cap&3)!=1 && (r.cap&3)!=2) || !expect(dwc+0x2c0,0x80020000,0))) return fail(Busy);
        // DWC_usb31 revisions listed by Linux drivers/usb/dwc3/core.h.
        switch (version) {
            case 0x3131302a: case 0x3132302a: case 0x3136302a: case 0x3137302a:
            case 0x3138302a: case 0x3139302a: case 0x3230302a: return true;
            default: return fail(Verify);
        }
    }
    bool repeater() {
        // The platform serializes EE0 reads/writes to the confirmed
        // PM8550B 0x7fd page. Keep an already initialized repeater warm.
        out.repeater=nx_eusb2::configure(false,true,[&](){return live();},
            [&](uint8_t reg,uint8_t &v) {
                const bool ok=hw.readRepeater(reg,v);
                out.pa=0x7fd00+reg; out.value=ok?v:UINT32_MAX;
                return ok;
            },[&](uint8_t reg,uint8_t v) {
                out.pa=0x7fd00+reg; out.value=v;
                out.touched=true; ++out.writes;
                return hw.writeRepeater(reg,v);
            },[&](unsigned us){hw.delayUs(us);});
        return out.repeater==nx_eusb2::Ready || fail(RepeaterError);
    }
    bool phyInit() {
        if (!write(bcr,1,1)) return false;
        hw.delayUs(150);
        if (!write(bcr,1,0) || !clocks(false)) return false;
        out.stage=Analog;
        // NX729J xo_board 76.8 MHz, RPMH_CXO_CLK /2 to TCSR_USB2.
        // FSEL=4, PLL divider 0xc8. Use the SM8550 Synopsys defaults
        // under POR. Never force VBUSVLDEXT0 or a UTMI test mode.
        if (!expect(phy+0x64,1,0) || !expect(phy+0x130,2,0) ||
            !expect(phy+0x94,1,0)) return false;
        struct Field { uint16_t off; uint8_t mask,value; };
        constexpr Field seq[]={
            {0x94,2,2}, {0x50,2,2}, {0x54,9,9}, {0x130,4,4},
            {0x98,0x40,0}, {0xb8,1,1}, {0x54,0x70,0x40},
            {0x5c,255,0xc8}, {0x60,255,0}, {0x58,0xfe,0},
            {0x68,255,0x21}, {0x6c,0xdf,0x50}, {0x70,7,0},
            {0x64,0x10,0x10}, {0x7c,0x7f,0x48}, {0x78,0xf8,0x18},
            {0x64,12,12}, {0x3c,1,1}, {0x54,6,2},
            {0x50,2,0}, {0x64,8,0}, {0x94,2,0}
        };
        for (const auto &f:seq) if (!write(phy+f.off,f.mask,f.value)) return false;
        return expect(phy+0x54,0x7f,0x4b) && expect(phy+0x64,0x1d,0x14);
    }
    bool role() {
        if (!expect(qs+8,UINT32_MAX,out.display.independent()?13:4)) return false;
        if (out.display.independent()) {
            // The independent clock is already selected. Never gate
            // that only live source or touch a DP-owned companion.
            if (inheritedPipe || !allowIndependent || !clocks(false)) return false;
        } else if (inheritedPipe) {
            // Retain the original PIPE. Never use UTMI fallback on loss of SS.
            if (!expect(dwc+0x2c0,0x80020000,0)) return false;
        } else {
            if (!write(qs+8,0x100,0x100)) return false;
            hw.delayUs(1000);
            if (!write(qs+8,9,9)) return false;
            hw.delayUs(1000);
            if (!write(qs+8,0x100,0)) return false;
        }
        if (!write(qs+0x10,1u<<28,0) || !expect(qs+0x10,UINT32_MAX,0) || !contact()) return false;
        out.stage=Role;
        if (!expect(dwc+0x110,0x3800,0x2000) || !expect(dwc+0x118,0xf3,0) ||
            !expect(dwc+0x704,0xc0000000,0) || !expect(dwc+0x70c,0x23c20000,0xc20000))
            return false;
        if (version<0x3139302a) {
            if (!write(dwc+0x110,0x800,0x800)) return false;
            hw.delayUs(100000);
            if (!write(dwc+0x110,0x800,0)) return false;
        }
        // SM8550's USB2 suspend quirks must hold before changing PRTCAP.
        // Never manipulate the companion PIPE or display lanes here.
        if (!contact() || !clocks(false) || !expect(dwc+0x110,0x3800,0x2000) ||
            !write(dwc+0x200,0x140,0) ||
            !write(dwc+0x110,0x3000,0x1000)) return false;
        // Let the host block settle after PRTCAP, as in NX729J's
        // QcomDwc3 handoff. From here on, never read device registers.
        hw.delayUs(20000);
        if (!contact() || !clocks(false)) return false;
        for (unsigned i=0;;++i) {
            uint32_t v;
            if (!read(dwc+0x118,v)) return false;
            if ((v&0x33)==1) break;
            if ((v&0x33) || i==100) return fail(Timeout);
            hw.delayUs(100);
        }
        return expect(dwc+0x200,0x140,0);
    }
    bool hostPath() {
        if (!clocks(false) || !expect(qs+8,UINT32_MAX,inheritedPipe?4:13) ||
            (inheritedPipe && !expect(dwc+0x2c0,0x80020000,0)) ||
            !expect(qs+0x10,UINT32_MAX,0) || !expect(qs+0x30,UINT32_MAX,0) ||
            !expect(dwc+0x110,0x3800,0x1000) || !expect(dwc+0x118,0x33,1) ||
            !expect(dwc+0x200,0x80020150,0)) return false;
        return true;
    }
    bool halted() {
        if (!hostPath()) return false;
        uint32_t cap;
        if (!read(base,cap)) return false;
        const unsigned op=cap&255, v=cap>>16;
        if ((v!=0x100 && v!=0x110 && v!=0x120) || op<32 || op>248 || (op&3) ||
            (xhciCap && cap!=xhciCap))
            return fail(Verify);
        // During first ownership transfer HCHalted may lag CNR. Only
        // poll USBSTS in the operational window until CNR clears. Bound
        // the wait by both clocks and iterations inside the original
        // lease. Any new CNR after the first clear is a lost handoff.
        const auto begin=last;
        for (unsigned i=0;;++i) {
            uint32_t st;
            if (!read(base+op+4,st)) return false;
            if (st&0x1704) return fail(Busy); // HSE, save/restore or HCE
            if (last-begin>=200) return fail(Timeout);
            if (!(st&0x800)) {
                if (!(st&1)) return fail(Busy);
                xhciCap=cap;
                return expect(base,UINT32_MAX,cap) && expect(base+op,UINT32_MAX,0) &&
                       expect(base+op+4,0x1f05,1);
            }
            if (xhciCap) return fail(Busy);
            if (i>=19) return fail(Timeout);
            hw.delayUs(10000);
            if (!contact() || !hostPath()) return false;
            if (last-begin>=200) return fail(Timeout);
        }
    }
public:
    Transition(Bus &bus,uint64_t ticket):hw(bus),generation(ticket) {}
    Transition(const Transition &)=delete;
    Transition &operator=(const Transition &)=delete;
    // Audit inherited clocks, aperture, core ID, DSTS and revision before
    // reserving an SMMU context. Always repeat the full check after mapping.
    Report audit(bool sourceAudit=false,bool displayAudit=false,bool independent=false,bool aux=false) {
        if (aux && (!displayAudit || sourceAudit || inheritedPipe)) {fail(Busy);return out;}
        if (independent && (!displayAudit || sourceAudit || inheritedPipe)) {fail(Busy);return out;}
        return inspect(sourceAudit,displayAudit,independent,aux);
    }
    // The dedicated D+/D- clock may also have been selected before
    // attaching a non-display dock. This grants no PIPE/DP ownership.
    Report auditUsb2(bool source) {
        if (inheritedPipe) { fail(Busy); return out; }
        return inspect(source,false,true,false);
    }
private:
    Report inspect(bool sourceAudit,bool displayAudit,bool independent,bool aux) {
        if (out.stage!=Initial || auditOnly) { fail(Busy); return out; }
        allowIndependent=independent;
        auditOnly=true;
        since=last=hw.nowMs();
        out.stage=Connection;
        if (!contact(sourceAudit,displayAudit,aux)) return out;
        out.stage=Handoff;
        if (!handoff()) return out;
        out.stage=Clocks;
        if (!clocks(true) || !contact(sourceAudit,displayAudit,aux)) return out;
        return out;
    }
public:
    // Require the SS contact, caps and idle GUSB3PIPECTL, but sample
    // the independent UTMI path before attempting a cold USB-only PHY.
    // This entry never writes and never grants a host role by itself.
    Report auditColdPipe() {
        if (out.stage!=Initial || auditOnly || inheritedPipe) { fail(Busy); return out; }
        inheritedPipe=true;
        return inspect(false,false,true,false);
    }
    // The board provider continuously checks the warm, unmodified PHY.
    Report pipe(bool passive) {
        if (out.stage!=Initial || auditOnly) { fail(Busy); return out; }
        inheritedPipe=true;
        return passive ? audit() : run();
    }
    Report runScreenHid(detail::DisplayClock prior={}) {
        if (out.stage!=Initial || auditOnly) { fail(Busy); return out; }
        screenHid=true;
        allowIndependent=prior.choice!=detail::DisplayClock::unknown;
        out.display=prior;
        return run();
    }
    Report runDataHid(detail::DisplayClock prior={}) {
        if (out.stage!=Initial || auditOnly) { fail(Busy); return out; }
        dataHid=true;
        allowIndependent=prior.choice!=detail::DisplayClock::unknown;
        out.display=prior;
        return run();
    }
    Report runUsb2Hid(bool source,detail::DisplayClock prior) {
        if (out.stage!=Initial || auditOnly || inheritedPipe ||
            prior.choice==detail::DisplayClock::unknown) { fail(Busy); return out; }
        sourceHid=source;
        allowIndependent=true;
        out.display=prior;
        return run();
    }
    Report run() {
        if (out.stage!=Initial) { fail(Busy); return out; }
        since=last=hw.nowMs();
        out.stage=Connection;
        if (!contact()) return out;
        out.stage=Handoff;
        if (!handoff()) return out;
        out.stage=Clocks;
        if (!clocks(true) || !contact()) return out;
        out.stage=Repeater;
        if (!repeater() || !contact()) return out;
        out.stage=Reset;
        if (!phyInit() || !contact()) return out;
        out.stage=Utmi;
        if (!role()) return out;
        out.stage=Controller;
        if (!halted() || !contact() || !halted() || !live()) return out;
        out.stage=Ready;
        return out;
    }
};

template<class Bus>
[[nodiscard]] Report prepare(Bus &hw,uint64_t generation) {
    return Transition<Bus>(hw,generation).run();
}
} // namespace nx_usb::hostphy
