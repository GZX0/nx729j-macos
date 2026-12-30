// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default: manual steps only. The optional nx-bl profile reserves the
// transmitter for the system brightness service. Status sends no packets.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include "NxPanelCore.h"
#include "NxAdspOnline.h"

extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));

namespace nx_panel {
static Session session{};
static unsigned claimed;
static bool sliderSelected() {
    char arg[3]={};
    return PE_parse_boot_arg_str("nx-bl",arg,sizeof arg) && arg[0]=='1' && !arg[1];
}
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
    bool trackEpoch=false;
    uint32_t epoch=0;
    bool displayOn() const {
        return desktopActive(&native_legacy_panel_off,native_legacy_swapstat) &&
               (!trackEpoch || blankFrames()==epoch);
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
    char target[6],observed[6],first[6],delayed[6],clocks[192];
    const int nc=snprintf(clocks,sizeof clocks,
        "gcc=%x power=%x cfg=%x cfg2=%x ahb=%x mdp=%x pclk=%x byte=%x intf=%x esc=%x version=%x ctrl=%x",
        s.gcc,s.power,s.cfg,s.cfg2,s.ahb,s.mdp,s.pixel,s.byte0,s.intf,s.esc,s.version,s.ctrl);
    auto report=[&](const char *clockInfo) {
        return snprintf(out,capacity,
            "DSI0 gate=%s stopped=%u rc=%d base=%u verified=%u packets=%u writes=%u rx=%x/%u "
            "%s stat=%x irq=%x trig=%x dma=%x len=%x tpg=%x "
            "ack=%x timeout=%x fifo=%x phy=%x clk=%x pll=%x lanes=%x "
            "phase=%s cmd=%x fired=%u txn=%x admit_lanes=%x target=%s observed=%s first=%s delayed=%s retries=%u edges=%u",
            gates[static_cast<unsigned>(s.gate)],unsigned(state.stopped),state.last,
            state.base,state.current,state.packets,state.writes,state.response,state.count,
            clockInfo,s.status,s.irq,s.trigger,s.dma,s.length,s.tpg,
            s.ack,s.timeout,s.fifo,s.phy,s.clock,s.pll,s.lanes,
            state.phase,state.command,unsigned(state.fired),state.status,state.admissionLanes,
            dbv(state.target,target),dbv(state.observed,observed),
            dbv(state.first,first),dbv(state.delayed,delayed),state.retries,state.rechecks);
    };
    // Keep transaction evidence even when unusually wide register values
    // and counters would overrun the fixed 512-byte sysctl snapshot.
    int n=nc>0 && unsigned(nc)<sizeof clocks ? report(clocks) : 0;
    if (n<=0 || unsigned(n)>=capacity) n=report("clocks=omitted");
    return n>0 && unsigned(n)<capacity ? n : 0;
}

static int nxPanelApply(int direction, unsigned amount) {
    if (direction < -1 || direction > 1 || amount<1 || amount>32) return EINVAL;
    if (nx_panel::sliderSelected()) return EBUSY;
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

extern "C" bool nx_panel_slider_selected() {
    if (!nx_panel::sliderSelected() || !nx_panel::profile()) return false;
    struct Setting { const char *key; char value; };
    constexpr Setting on[]={{"nx-panel",'4'},{"offline-legacy-unit-scale",'2'},
        {"offline-legacy-phase",'4'},{"offline-legacy-gop",'1'},{"fb-gpu",'0'},
        {"usb",'0'},{"cam",'0'},{"buttons",'2'},{"native-ufs-root",'1'}};
    for (const auto &item:on) {
        char v[3]={};
        if (!PE_parse_boot_arg_str(item.key,v,sizeof v) || v[0]!=item.value || v[1]) return false;
    }
    constexpr const char *exclude[]={"backlight","nx-batt-ps","adsp-fw","nx-wait"};
    for (const char *key:exclude) {
        char v[3]={};
        if (PE_parse_boot_arg_str(key,v,sizeof v)) return false;
    }
    // The online entry only arms a manual request. Require the same
    // complete profile as Wi-Fi and ADSP, even before a request is made.
    static constexpr char policy[] __attribute__((used)) = "NX729J-DSI-online-v1";
    char value[3]={};
    if (PE_parse_boot_arg_str("nx-co",value,sizeof value))
        return nx_online::selected() && nx_online::allowed();
    return nx_online::digit("adsp",0) && !PE_parse_boot_arg_str("battery",value,sizeof value);
}
extern "C" bool nx_panel_epoch(uint32_t *epoch) {
    nx_panel::Bus bus;
    if (!epoch || !bus.displayOn()) return false;
    *epoch=bus.blankFrames();
    return bus.displayOn() && *epoch==bus.blankFrames();
}
// Only the dedicated backlight work loop enters here. Zero requests
// the initial double read and is never forwarded as a brightness level.
extern "C" int nx_panel_move(unsigned goal, uint32_t epoch, unsigned *actual) {
    if (!actual || !nx_panel_slider_selected()) return ENOTSUP;
    nx_panel::Claim lock;
    if (!lock.held) return EAGAIN;
    auto &s=nx_panel::session;
    nx_panel::Bus bus;
    bus.trackEpoch=true;
    bus.epoch=epoch;
    if (!bus.displayOn()) return EBUSY;
    if (!goal && (s.base || s.packets || s.stopped)) return EALREADY;
    if (!bus.open()) return ENOMEM;
    s.last=goal ? s.slider(bus,goal,epoch) : s.step(bus,0);
    if (s.last) return s.last;
    if (s.base!=nx_slider::high || !nx_slider::scale(s.current)) return ERANGE;
    *actual=s.current;
    return 0;
}
