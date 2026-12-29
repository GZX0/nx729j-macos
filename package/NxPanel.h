// SPDX-License-Identifier: BSD-2-Clause-Patent
// Include in one kernel translation unit. No boot hook. Only manual steps
// (root-only sysctl) initiate a transaction. Status never sends packets.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include "NxPanelCore.h"

extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));

namespace nx_panel {
static Session session{};
static unsigned claimed;
struct Claim {
    bool held = !__atomic_exchange_n(&claimed,1u,__ATOMIC_ACQUIRE);
    ~Claim() { if (held) __atomic_store_n(&claimed,0u,__ATOMIC_RELEASE); }
};
static bool profile() {
    struct Option { const char *key; unsigned value; };
    constexpr Option exact[] = {
        {"nx-touch",2}, {"wifi",5}, {"nx-dma",1},
        {"nx-wcn-power",1}, {"dpu-scanout",0}, {"board-clock",0},
        {"platform-sleep",0}, {"memory-outside",0}
    };
    constexpr const char *off[] = {"disp-standby","dp","backlight","dpu-vblank",
                                   "dpu-ubwc","panel-bias-sleep","nx-lfw"};
    unsigned value=0;
    if (!PE_parse_boot_argn("nx-panel",&value,sizeof value) || (value!=3 && value!=4)) return false;
    for (const auto &o : exact)
        if (!PE_parse_boot_argn(o.key,&value,sizeof value) || value!=o.value) return false;
    for (const char *key : off)
        if (PE_parse_boot_argn(key,&value,sizeof value) && value) return false;
    return true;
}
struct Region {
    IOMemoryMap *mapping=nullptr;
    uintptr_t base=0;
    bool map(uint64_t pa, unsigned size) {
        IODeviceMemory *memory=IODeviceMemory::withRange(pa,size);
        if (!memory) return false;
        mapping=memory->map(kIOMapAnywhere|kIOMapInhibitCache);
        memory->release();
        if (mapping) base=static_cast<uintptr_t>(mapping->getVirtualAddress());
        return base!=0;
    }
    ~Region() { if (mapping) mapping->release(); }
    uint32_t load(unsigned off) const {
        return *reinterpret_cast<volatile uint32_t *>(base+off);
    }
};
struct Bus {
    Region global, display, dsi;
    bool displayOn() const {
        return desktopActive(&native_legacy_panel_off,native_legacy_swapstat);
    }
    uint32_t blankFrames() const {
        // Detect a blank and wake that both occurred while the caller slept.
        // displayOn() already requires the weak swap statistics export.
        return __atomic_load_n(&native_legacy_swapstat[8],__ATOMIC_ACQUIRE);
    }
    bool open() {
        return global.map(0x124000,0x4000) && display.map(0xaf08000,0x4000) &&
               dsi.map(0xae94000,0x400);
    }
    uint32_t gcc() const { return global.load(0x3004); } // GCC_DISP_AHB_CLK 0x27004
    uint32_t cc(unsigned off) const { return display.load(off-0x8000); }
    uint32_t rd(Reg off) const { return dsi.load(off); }
    void wr(Reg off, uint32_t value) const {
        *reinterpret_cast<volatile uint32_t *>(dsi.base+off)=value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void wait(unsigned us) const { IODelay(us); }
    void sleepMs(unsigned ms) const { IOSleep(ms); }
};
} // namespace nx_panel

extern "C" int nx_panel_status(char *out, unsigned capacity) {
    if (!out || capacity<512) return 0;
    nx_panel::Claim lock;
    if (!lock.held) return snprintf(out,capacity,"panel busy");
    const auto &state=nx_panel::session;
    nx_panel::Bus bus;
    nx_panel::Sample s;
    if (nx_panel::profile()) {
        if (!bus.displayOn()) s.gate=nx_panel::Gate::Display;
        else if (!bus.open()) s.gate=nx_panel::Gate::Mapping;
        else nx_panel::acquireIdle(bus,s);
    }
    const char *const gates[]={"profile","map","display","gcc","power","branch","version",
                              "mode","owner","fault","busy","ready"};
    static_assert(sizeof(gates)/sizeof(gates[0])==static_cast<unsigned>(nx_panel::Gate::Ready)+1,
                  "missing panel gate name");
    auto dbv=[](unsigned value, char (&digits)[6]) -> const char * {
        if (value>0xffff) return "na";
        snprintf(digits,sizeof digits,"%u",value);
        return digits;
    };
    char target[6],observed[6],first[6],delayed[6],clocks[160];
    const int nc=snprintf(clocks,sizeof clocks,
        "gcc=%x power=%x cfg=%x cfg2=%x ahb=%x mdp=%x pclk=%x byte=%x intf=%x esc=%x",
        s.gcc,s.power,s.cfg,s.cfg2,s.ahb,s.mdp,s.pixel,s.byte0,s.intf,s.esc);
    auto report=[&](const char *clockInfo) {
        return snprintf(out,capacity,
            "DSI0 gate=%s stopped=%u rc=%d base=%u verified=%u packets=%u writes=%u rx=%x/%u "
            "%s version=%x ctrl=%x stat=%x irq=%x trig=%x dma=%x len=%x tpg=%x "
            "ack=%x timeout=%x fifo=%x phy=%x clk=%x pll=%x lanes=%x "
            "phase=%s cmd=%x fired=%u txn=%x target=%s observed=%s first=%s delayed=%s retries=%u",
            gates[static_cast<unsigned>(s.gate)],unsigned(state.stopped),state.last,
            state.base,state.current,state.packets,state.writes,state.response,state.count,
            clockInfo,s.version,s.ctrl,s.status,s.irq,s.trigger,s.dma,s.length,s.tpg,
            s.ack,s.timeout,s.fifo,s.phy,s.clock,s.pll,s.lanes,
            state.phase,state.command,unsigned(state.fired),state.status,
            dbv(state.target,target),dbv(state.observed,observed),
            dbv(state.first,first),dbv(state.delayed,delayed),state.retries);
    };
    // Keep transaction evidence even when unusually wide register values
    // and counters would overrun the fixed 512-byte sysctl snapshot.
    int n=nc>0 && unsigned(nc)<sizeof clocks ? report(clocks) : 0;
    if (n<=0 || unsigned(n)>=capacity) n=report("clocks=omitted");
    return n>0 && unsigned(n)<capacity ? n : 0;
}

static int nxPanelApply(int direction, unsigned amount) {
    if (direction < -1 || direction > 1 || amount<1 || amount>32) return EINVAL;
    nx_panel::Claim lock;
    if (!lock.held) return EBUSY;
    nx_panel::Bus bus;
    auto &state=nx_panel::session;
    state.last=!nx_panel::profile() ? ENOTSUP : !bus.displayOn() ? EBUSY :
               !bus.open() ? ENOMEM : state.step(bus,direction,amount);
    return state.last;
}

extern "C" int nx_panel_step(int direction) { return nxPanelApply(direction,32); }
extern "C" int nx_panel_delta(int delta) {
    if (!delta || delta < -32 || delta > 32) return EINVAL;
    return nxPanelApply(delta<0 ? -1 : 1, unsigned(delta<0 ? -delta : delta));
}
