// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host simulation of the real DPU / external display callbacks, without IOKit.
#include <assert.h>
#include <string.h>
#include "ShengDp.h"
#include "NxDpMode.h"

struct IOLock { bool held; };
struct IOMemoryMap {};
#include "nx_ext0.inc"
static ShengDpState *volatile gDp;
void IOLockLock(IOLock *l) { assert(!l->held); l->held=true; }
void IOLockUnlock(IOLock *l) { assert(l->held); l->held=false; }
#include "nx_ext1.inc"

struct Hardware {
    bool irq, running, detach, rawLow;
    unsigned timeouts, writes, starts, left, right, fmt, op, fill;
} hw;
void irqEnable(bool on) { hw.irq=on; }
static auto vblankPointer=&irqEnable;
#define sheng_ext_vblank_enable (*vblankPointer)
void IOLog(const char *,...) {}
void IODelay(unsigned) {}
void wr32(uintptr_t base,uint32_t offset,uint32_t value) {
    assert(gDp->lock->held);
    ++hw.writes;
    if (base!=gDp->mdss.va) return;
    if (offset==SHENG_DPU_INTF0) hw.running=value!=0;
    if (offset==SHENG_DPU_INTF0+0x90) assert(value==0x213f);
    if (offset==SHENG_DPU_DMA4+0x14) hw.left=value;
    if (offset==SHENG_DPU_DMA5+0x14) hw.right=value;
    if (offset==SHENG_DPU_DMA4+0x30) hw.fmt=value;
    if (offset==SHENG_DPU_DMA4+0x38) hw.op=value;
    if (offset==SHENG_DPU_DMA4+0x3c) hw.fill=value;
    assert(offset!=SHENG_DPU_DMA4+0x44 && offset!=SHENG_DPU_DMA5+0x44);
}
uint32_t rd32(uintptr_t base,uint32_t offset) {
    if (base==gDp->mdss.va) return 0;
    assert(offset==SHENG_DP_MAINLINK_READY);
    return !hw.rawLow;
}
bool waitMask(uintptr_t,uint32_t off,uint32_t,uint32_t,unsigned,unsigned) {
    assert(off==SHENG_DP_MAINLINK_READY && hw.running && hw.irq && !gDp->dpuActiveFlag);
    if (hw.detach) gDp->pending.announce();
    if (!hw.timeouts) return true;
    --hw.timeouts;
    return false;
}
bool mapWin(MmioWin &win,uint64_t pa,uint64_t) { win.va=pa; return true; }
bool dpTrainAt(ShengDpState *,uint32_t,uint8_t,bool) { assert(false); return false; }
bool dpProgramStream(ShengDpState *st,const ShengDpTiming &m,bool tpg,bool send) {
    assert(!tpg && !send && !hw.running);
    ++hw.starts;
    st->pixelClkOn=true;
    st->snap.active_mode=m;
    st->snap.active_mode_valid=1;
    return true;
}
#include "nx_ext2.inc"
#include "nx_ext3.inc"
#include "nx_ext4.inc"

constexpr unsigned kExtColorID=200,kExtTimingBase=2000;
static unsigned gExtStats[12],native_external_display_active,notifications;
using IOReturn=int;
enum { kIOReturnSuccess=0,kIOReturnBadArgument=-1,kIOReturnNotReady=-2,kIOReturnIOError=-3 };
struct OriginalLegacySwapRequest {};
struct IOMobileFramebufferLegacy {
    virtual IOReturn setDigitalOutMode(uint32_t,uint32_t) { assert(false); return -1; }
    void completeCurrentSwap() {}
};
struct Timer { void cancelTimeout() {} };
void native_legacy_hotplug_notify(void *,int on) {
    assert(hw.running==bool(on) && hw.irq==bool(on));
    ++notifications;
}
void native_legacy_set_refresh_properties(void *) { assert(hw.running); }
void nanoseconds_to_absolutetime(uint64_t n,uint64_t *out) { *out=n; }
struct Display final : IOMobileFramebufferLegacy {
    ShengDpTiming modes[SHENG_DP_MAX_MODES]{},activeMode{};
    unsigned modeCount{},activeModeIdx{},activeTimingID{},activeWidth{},activeHeight{},vsyncHz{};
    uint64_t vsyncInterval{};
    bool connected{},fenceCaptured{},transferred{},asleep{};
    unsigned scratchIova{},scratchStride{},noBuffer{},published{},armed{},drops{};
    Timer *fenceTimer{},*latchTimer{},*vsyncFallbackTimer{};
    const OriginalLegacySwapRequest *fenceFor{},*latchRequest{};
    bool publishEdidProperties() {
        modeCount=sheng_dp_get_modes(modes,SHENG_DP_MAX_MODES);
        if (!modeCount) return false;
        activeModeIdx=0;
        activeTimingID=kExtTimingBase;
        activeMode=modes[0];
        activeWidth=activeMode.h_active;
        activeHeight=activeMode.v_active;
        vsyncHz=activeMode.refresh_hz;
        return true;
    }
    bool ensureScratch(unsigned w,unsigned) {
        assert(!hw.running);
        if (noBuffer) { --noBuffer; return false; }
        scratchIova=nx_dp_mode::window(7);
        scratchStride=w*4;
        return true;
    }
    bool dispClockReady() const { return !asleep; }
    void installBootDimensions(unsigned w,unsigned h) {
        assert(hw.running && hw.irq && gDp->dpuWidth==w && gDp->dpuHeight==h);
        ++published;
    }
    void setProperty(const char *,unsigned,unsigned) {}
    void announcePowered(bool on) { assert(connected==on && hw.running==on); }
    void armFallbackVsync() { assert(connected && hw.running); ++armed; }
    void releaseDirectSlots() { assert(!hw.running && !hw.irq); ++drops; }
    bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *) { return false; }
    void removeValidated(const OriginalLegacySwapRequest *) {}
    const OriginalLegacySwapRequest *pendingSwapRequest() { return nullptr; }
    void clearValidated() {}
#include "nx_ext5.inc"
};

void init(ShengDpState &st) {
    static IOLock lock;
    assert(!lock.held);
    hw={};
    notifications=0;
    st={};
    gDp=&st;
    st.lock=&lock;
    st.dpMmio.va=0x10000;
    st.linkClkOn=true;
    auto &s=st.snap;
    s.cr_ok=s.eq_ok=s.trained=s.dp_active=s.alt_valid=s.hpd_state=s.dpcd_ok=1;
    s.edid.valid=s.active_mode_valid=1;
    s.dpcd.max_link_rate_khz=810000;
    s.dpcd.max_lanes=4;
    s.link_rate_khz=270000;
    s.link_lanes=2;
    st.sinkEvent=s.alt_count=19;
    nx_dp_mode::video(s.edid,97);
    nx_dp_mode::video(s.edid,16);
    nx_dp_mode::video(s.edid,4);
    s.active_mode=s.edid.modes[1];
    s.edid_bytes=256;
}

int main() {
    ShengDpState st{};
    init(st);
    auto &s=st.snap;
    st.dpLevel=3;
    unsigned count=0;
    const auto cb=[](bool plug,void *ctx) {
        assert(!gDp->lock->held);
        *static_cast<unsigned *>(ctx)+=plug ? 1 : 2;
    };
    notifyHotplugUnlocked(&st,true);
    assert(!st.hotplugReported);
    st.pending.announce();
    sheng_dp_set_hotplug_cb(cb,&count);
    notifyHotplugUnlocked(&st,true);
    assert(count==0 && !st.hotplugReported);
    st.pending.applied();
    notifyHotplugUnlocked(&st,true);
    notifyHotplugUnlocked(&st,true);
    assert(count==1 && st.hotplugReported);
    sheng_dp_set_hotplug_cb(nullptr,nullptr);
    sheng_dp_set_hotplug_cb(cb,&count);
    assert(count==2);
    st.pending.announce();
    notifyHotplugUnlocked(&st,false);
    assert(count==4 && !st.hotplugReported);
    st.pending.applied();
    sheng_dp_set_hotplug_cb(nullptr,nullptr);
    ShengDpTiming modes[16]{},active{};
    uint8_t bytes[512]{};
    assert(sheng_dp_get_edid(bytes,255)==0 && sheng_dp_get_edid(bytes,512)==256);
    assert(sheng_dp_get_modes(modes,16)==2);
    assert(modes[0].preferred && !modes[1].preferred && modes[0].h_active==1920 && modes[1].h_active==1280);
    assert(sheng_dp_get_active_mode(&active) && active.h_active==1920);
    assert(sheng_dp_get_modes(modes,1)==1);
    Display d;
    d.noBuffer=1;
    d.handleHotplugOnGate(true);
    assert(!d.published && !d.connected && !hw.writes && !notifications);
    hw.rawLow=true;
    d.handleHotplugOnGate(true);
    assert(!d.connected && !d.published && !hw.running && !hw.irq && !st.dpuActiveFlag);
    assert(!sheng_dp_get_active_mode(&active) && !sheng_dp_get_modes(modes,16));
    init(st);
    d.handleHotplugOnGate(true);
    assert(d.published==1 && d.connected && hw.starts==1 && notifications==1);
    assert(st.dpuActiveFlag && st.dpuActive && hw.irq && hw.running);
    assert(d.setDigitalOutMode(199,2000)==kIOReturnBadArgument);
    assert(d.setDigitalOutMode(200,1999)==kIOReturnBadArgument);
    assert(d.setDigitalOutMode(200,2002)==kIOReturnBadArgument);
    assert(d.setDigitalOutMode(200,2000)==0 && d.published==1 && d.armed==1);
    auto bad=modes[0];
    ++bad.pixel_clock_khz;
    auto before=hw.writes;
    assert(!sheng_dp_dpu_start(&bad,0x20000000,7680,true));
    assert(!sheng_dp_dpu_start(&s.edid.modes[0],0x20000000,15360,true));
    assert(!sheng_dp_dpu_start(&modes[0],0,7680,true));
    assert(!sheng_dp_dpu_flip(0,7680,1920,1080,true));
    for (unsigned i=0;i<16;++i) {
        const unsigned base=0x10000000u+(i<<26);
        assert(nx_dp_mode::frame(1920,1080,base,7680)==(i>=4 && i<=7));
        assert(!nx_dp_mode::frame(1920,1080,base+4096,7680));
    }
    assert(!sheng_dp_dpu_flip(0x20000001,7680,1920,1080,false));
    assert(!sheng_dp_dpu_flip(0xfff00000,7680,1920,1080,false));
    assert(!sheng_dp_dpu_flip(0x20000000,7676,1920,1080,false));
    assert(!sheng_dp_dpu_flip(0x20000000,32768,1920,1080,false));
    assert(!sheng_dp_dpu_flip(0x20000000,7680,1280,720,false));
    st.pending.announce();
    assert(!sheng_dp_is_ready() && !sheng_dp_get_modes(modes,16) && !sheng_dp_get_edid(bytes,512));
    assert(!sheng_dp_dpu_flip(0x20000000,7680,1920,1080,false));
    assert(d.setDigitalOutMode(200,2001)==kIOReturnNotReady);
    st.pending.applied();
    ++s.alt_count;
    assert(!sheng_dp_is_ready() && !sheng_dp_get_active_mode(&active));
    ++st.sinkEvent;
    st.systemSleeping=true;
    assert(d.setDigitalOutMode(200,2001)==kIOReturnNotReady);
    st.systemSleeping=false;
    s.eq_ok=0;
    assert(!sheng_dp_is_ready());
    s.eq_ok=1;
    s.dpcd.downstream_present=1;
    assert(!sheng_dp_is_ready());
    s.sink_count=1;
    assert(sheng_dp_is_ready() && before==hw.writes && hw.running && hw.irq && !d.drops);
    assert(sheng_dp_dpu_flip(0x20000000,7680,1920,1080,false) && s.dpu_flips==1);
    assert(hw.fmt==0x237ff && hw.op==0x80000000 && hw.fill==0xff000000);
    assert(sheng_dp_dpu_flip(0x20000000,7680,1920,1080,true));
    assert(hw.fmt==0x4237ff && hw.op==0x80000000 && hw.fill==0xff000000);
    assert(hw.left==0x20000000 && !hw.right);
    assert(d.setDigitalOutMode(200,2001)==0);
    assert(d.published==2 && d.armed==2 && d.drops==1 && hw.starts==2);
    assert(d.activeWidth==1280 && gExtStats[1]==1280 && gExtStats[4]==2001 && st.dpuWidth==1280);
    assert(sheng_dp_get_modes(modes,16)==2 && modes[0].h_active==1280 && modes[0].preferred);
    d.noBuffer=1;
    assert(d.setDigitalOutMode(200,2000)==kIOReturnIOError);
    assert(d.connected && d.published==2 && hw.starts==3 && st.dpuWidth==1280 && d.armed==3);
    hw.timeouts=1;
    assert(d.setDigitalOutMode(200,2000)==kIOReturnIOError);
    assert(d.connected && d.published==2 && hw.starts==5 && st.dpuWidth==1280 && d.armed==4);
    assert(s.active_mode_valid && s.mainlink_ready && hw.irq && hw.running && notifications==1);
    hw.timeouts=2;
    assert(d.setDigitalOutMode(200,2000)==kIOReturnIOError);
    assert(!d.connected && d.published==2 && hw.starts==7 && !hw.running && !hw.irq);
    assert(!native_external_display_active && !gExtStats[0] && notifications==2);
    init(st);
    s.link_rate_khz=810000;
    s.link_lanes=4;
    s.four_lane=1;
    s.active_mode=s.edid.modes[0];
    d.handleHotplugOnGate(true);
    assert(d.connected && s.dpu_dual && st.dpuWidth==3840 && d.modeCount==3 && notifications==1);
    assert(sheng_dp_dpu_flip(0x20000000,15360,3840,2160,false));
    assert(hw.left==0x20000000 && hw.right==0x20000000);
    hw.detach=true;
    assert(d.setDigitalOutMode(200,2001)==kIOReturnIOError);
    assert(!d.connected && !st.dpuActiveFlag && !hw.irq && !hw.running && notifications==2);
    assert(hw.starts==2 && !st.pending.quiet() && !st.lock->held);
}
