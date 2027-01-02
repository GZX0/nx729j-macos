// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, GCC only. Linux v6.18.66 gcc-sm8550.c, clk-rcg2.c and
// Sm8550GeniUart.c. Never read the UART block while its clock is unknown.
#pragma once
#include <stdint.h>

namespace nx_bt {
struct UartClock {
    enum State : unsigned { Skipped, Unmapped, Invalid, Changed, Stable };
    State state=Skipped;
    unsigned votes=0, off=0;
    bool pllVote=false, dfs=false, updating=false;
    unsigned source=0; // nominal configured Hz, never a measurement
    unsigned cfg=0, hwcg=0;
    // Bits 0..3 are shared core, slave AHB, master AHB and core 2x.
    // Bit 4 is SE0 (left shoulder). Bit 10 is SE6 (UART14).
    static constexpr unsigned relevant=0x41f, cfgMask=0x10371f;
    // SM8550 parent maps 0 and 8 both use mux 0 for BI_TCXO.
    // clk-rcg2.c: CFG_HW_CLK_CTRL controls gating, not the mux or HID.
    // HID=0 bypasses division and HID=1 divides by one. Takes masked CFG.
    static constexpr unsigned hwControl=1u<<20;
    static constexpr bool crystal(unsigned cfg) { return !(cfg&~(hwControl|1u)); }
    static constexpr unsigned halted=1u<<31, autoGate=1u<<1;
    enum : unsigned { Se0=0x1e004, Se6=0x1e754, Cmd=0x1e760, Dfs=0x1e774,
                      Double=0x23004, Master=0x233cc, Slave=0x233d0, Core=0x233d4,
                      Vote=0x52010, Pll=0x52018 };
    struct Field { unsigned offset, mask; };
    // Read only the selected status fields, not the UART, TLMM, RX FIFO,
    // IRQ status, clock enables on other wrappers or DRV2 TCS.
    static constexpr Field fields[]={
        {Vote,relevant},{Pll,1},{Core,halted},{Slave,halted|autoGate},
        {Master,halted|autoGate},{Double,halted},{Se0,halted},{Se6,halted},
        {Dfs,1},{Cmd,1},{Cmd+4,cfgMask},{Cmd+8,0xffff},{Cmd+12,0xffff},{Cmd+16,0xffff}
    };
    static constexpr unsigned fieldCount=sizeof(fields)/sizeof(fields[0]);
    bool matchesInitial() const {
        return state==Stable && !dfs && !updating && cfg==0x2601 && source==7372800 && pllVote &&
               (votes&0x40f)==0x40f && !(off&0x40f);
    }
    // A source match does not mean the branch is on or that we own it.
    template<class Read,class Fence>
    void sample(Read read,Fence fence) {
        *this={};
        uint32_t data[fieldCount]{};
        for (unsigned i=0;i<fieldCount;++i) {
            const unsigned v=read(fields[i].offset);
            if (v==UINT32_MAX) { state=Invalid; return; }
            data[i]=v&fields[i].mask;
        }
        fence();
        for (unsigned i=fieldCount;i;--i) {
            const auto &f=fields[i-1];
            const unsigned v=read(f.offset);
            if (v==UINT32_MAX) { state=Invalid; return; }
            if ((v&f.mask)!=data[i-1]) { state=Changed; return; }
        }
        state=Stable;
        votes=data[0];
        pllVote=data[1]!=0;
        for (unsigned i=0;i<6;++i) if (data[i+2]&halted) off|=1u<<(i==5?10:i);
        // The two AHB CBCRs have separate hardware clock gating controls.
        // A halted branch with this bit set may simply be idle.
        hwcg=((data[3]&autoGate)?1u:0u) | ((data[4]&autoGate)?2u:0u);
        dfs=data[8]!=0;
        updating=data[9]!=0;
        cfg=data[10];
        if (dfs || updating) return;
        // Bypass ignores retained fractional M/N/D settings. Keep the
        // hardware control bit in the snapshot and in the stability check.
        if (crystal(cfg)) { source=19200000; return; }
        // GPLL0 even output, divide by one, dual edge M/N. The actual
        // oscillator rate, post-divider and PLL lock remain unmeasured.
        if (cfg!=0x2601) return;
        const auto fraction=[&](unsigned m,unsigned n) {
            return data[11]==m && data[12]==((~(n-m))&65535u) && data[13]==((~n)&65535u);
        };
        if (fraction(384,15625)) source=7372800;
        else if (fraction(64,375)) source=51200000;
    }
    const char *name() const {
        return state==Stable?"stable":state==Changed?"changed":state==Unmapped?"unmapped":
               state==Invalid?"invalid":"skipped";
    }
};
} // namespace nx_bt
