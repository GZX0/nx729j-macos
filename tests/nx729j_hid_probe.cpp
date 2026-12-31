// SPDX-License-Identifier: BSD-2-Clause-Patent
// A single controller from VBUS grant and Address Device through the real
// boot HID adapter. Reuse the old hub and child xHC models in sequence;
// every transfer still passes through a doorbell and its event ring.
#include "MockHid.h"
#include "NxUsbHidDevice.h"
#include "NxHub.h"
#include "NxHidTransfer.h"
#include "NxHostDma.h"
#include "nx729j_usb_fixture.h"
#include <string.h>

namespace upstream {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main runStandaloneHubTests
#include "nx729j_usb_hub.cpp"
#undef main
#pragma GCC diagnostic pop
}
namespace downstream {
#define main runStandaloneTransferTests
#include "nx729j_hid_transfer.cpp"
#undef main
}

using namespace nx_usb::xhci;
// Observe actual MMIO order, independently of the final register values.
// The DWC3 high-before-low quirk applies to ERSTBA alone.
struct PointerOrder {
    unsigned index=0,barrier=0,completed=0;
    bool high=false;
    void observe(unsigned offset,unsigned value,unsigned fences,unsigned slots) {
        constexpr unsigned op=upstream::Bus::op, ir=upstream::Bus::ir;
        const unsigned expected[][2]={
            {op+0x38,slots}, {op+0x30,iova(dcbaa)}, {op+0x34,0},
            {op+0x18,iova(commands)|1}, {op+0x1c,0},
            {ir+8,1}, {ir+20,0}, {ir+16,iova(erst)},
            {ir+24,iova(events)}, {ir+28,0}, {op,1}
        };
        if (index<sizeof expected/sizeof *expected) {
            assert(offset==expected[index][0] && value==expected[index][1]);
            if (index==2 || index==4 || index==7 || index==9) assert(fences>barrier);
            barrier=fences;
            ++index;
        } else if (high) {
            assert(offset==ir+28 && !value && fences>barrier);
            ++completed;high=false;
        } else if (offset==ir+24) {
            assert(value==(iova(events+16*((completed+1)%256))|8));
            barrier=fences;high=true;
        } else {
            assert(offset!=ir+28 && offset!=ir+20 && offset!=ir+16 && offset!=ir+8);
            assert(offset!=op+0x18 && offset!=op+0x1c && offset!=op+0x30 && offset!=op+0x34);
        }
    }
    void finish(unsigned events) const {
        assert(index==11 && !high && completed && completed==events);
    }
};

struct InputHub : upstream::Dock {
    downstream::Model children;
    PointerOrder order{};
    bool handoff=false,disabled=false,external=true,dirty=false,dropDuringSettle=false;
    unsigned peak=0,passes=0,settle=5,settled=0,atRevoke=0;
    InputHub(unsigned stride,upstream::Defect fault=upstream::Defect::None,unsigned ticket=1)
        : Dock(3,2,fault,stride,1,ticket),children(stride) {
        external=fault!=upstream::Defect::BusPowered && fault!=upstream::Defect::NoPower;
        children.ttBits=32;
        children.attach(1,hid::Keyboard,hid::Low);
        children.attach(2,hid::Mouse,hid::Full);
        children.device[1].packet(0x81,8,2,0,4);
        children.device[2].packet(0x82,3,1,11,0xf9);
    }
    void delayUs(unsigned us) {
        Bus::delayUs(us);
        if (snapshots && !handoff) {
            settled+=us;
            if (dropDuringSettle) cable=false;
        }
    }
    // Dock checks the original one-slot layout. This entry additionally
    // enables four downstream slots, all with empty contexts at startup.
    bool startController() {
        assert(!running && lease && cable && barriers && reg(op+0x38)==5);
        assert(reg(op+0x30)==iova(dcbaa) && reg(op+0x18)==(iova(commands)|1));
        assert(reg(ir+8)==1 && reg(ir+16)==iova(erst) && reg(ir+24)==iova(events));
        for (unsigned id=2;id<=5;++id) assert(!mem.get(dcbaa+8*id) && !mem.get(dcbaa+8*id+4));
        reg(op)=1;reg(op+4)=0;running=true;
        return ++nwrite!=badWrite;
    }
    void adopt() {
        assert(active && running && sets==1 && !releases && classReads==1 && snapshots==1);
        assert(settled>=settle*2000);
        assert(devConfig==3 && reg(ir+24)==iova(events+16*event));
        assert(nextCmd==commands+(afterSuper?7:4)*16 && offset>=control && offset<control+4096 && !(offset&15));
        children.command.init(commands,256,(nextCmd-commands)/16);
        children.slot[1].ep0.init(control,256,(offset-control)/16);
        children.produced=children.consumed=event;
        children.selection=devConfig;
        children.deviceStatus=external;
        handoff=true;
    }
    bool controllerWrite(unsigned off,uint32_t value) {
        assert(lease && cable && running && active && !disabled && barriers);
        ++nwrite;
        children.fence();
        // Preserve the real producer positions and all of the earlier
        // completions. No empty-ring shortcut between the two models.
        memcpy(children.data,data,sizeof children.data);
        const auto cmd=children.command.base+16*children.command.position;
        auto &ep0=children.slot[1].ep0;
        if (off==db+4 && mem.get(ep0.base+16*ep0.position)==0x900) {
            assert(value==1 && !releases && devConfig==3 && !reg(op+4));
            for (unsigned id=2;id<=5;++id) assert(!children.slot[id].enabled);
            const auto setup=ep0.take(children.mem),status=ep0.take(children.mem);
            assert(!mem.get(setup+4) && mem.get(setup+8)==8 && (mem.get(setup+12)&~1u)==0x840);
            assert(!mem.get(status) && !mem.get(status+4) && !mem.get(status+8));
            assert((mem.get(status+12)&~1u)==0x11020);
            children.selection=devConfig=0;
            ++releases;
            children.event(status,1,1);
        } else if (off==db && mem.get(cmd+12)==((1u<<24)|(10u<<10)|1u)) {
            assert(releases==1 && !devConfig);
            assert(!value && !mem.get(cmd) && !mem.get(cmd+4) && !mem.get(cmd+8));
            for (unsigned id=2;id<=5;++id)
                assert(!children.slot[id].enabled && !mem.get(dcbaa+8*id));
            assert(children.command.take(children.mem)==cmd);
            children.event(cmd,1,0);
            disabled=true;
        } else {
            assert(children.store32(off,value));
        }
        memcpy(data,children.data,sizeof children.data);
        return nwrite!=badWrite;
    }
    bool store32(unsigned off,uint32_t value) {
        order.observe(off,value,barriers,5);
        if (off==op && value) return startController();
        if (!handoff && off==db && snapshots==1) adopt();
        if (handoff && (off==ir+24 || off==ir+28)) {
            // ERDP can acknowledge the last Disable Slot command.
            assert(lease && cable && running && active && barriers);
            ++nwrite;
            children.fence();
            assert(children.store32(off,value));
            if (off==ir+24) reg(off)=value&~8u;
            return nwrite!=badWrite;
        }
        if (handoff && off!=op) return controllerWrite(off,value);
        const unsigned before=offset;
        // The legacy powered-dock test requires a grant before seeing
        // even the two read-only status queries. Here they precede permit.
        const bool preflight=off==db+4 && bells>=6 && !checked;
        if (preflight) { assert(mem.get(offset)==0x880 || mem.get(offset)==0x80);++checked; }
        const bool ok=Dock::store32(off,value);
        if (preflight) --checked;
        if (off==db+4 && before!=offset) {
            const auto request=mem.get(before);
            if (request==0x80 && !external) data[buffer]=0;
            if (request==0xa0 && dirty) mem.put(dcbaa+16,iova(downstream::Model::map(2)));
            // Two removable ports. Retain the dock's 32-bit TT think time.
            if (request==0x290006a0) {
                data[buffer+5]=uint8_t(settle);data[buffer+7]=0;
            }
        }
        return ok;
    }
};

struct Worker {
    InputHub &bus;
    nx_usb_hid::Sink sink{};
    unsigned limit=500,revokeMs=0;
    bool reversed=false;
    unsigned baseMs=0;
    bool longRun=false;
    bool permit(uint32_t vidpid,unsigned totalMa,bool selfPowered) {
        assert(vidpid==0x55010042 && bus.lease && bus.cable);
        if (totalMa>bus.peak) bus.peak=totalMa;
        ++bus.checked;
        if (revokeMs && nowMs()>=revokeMs) {
            if (!bus.atRevoke) bus.atRevoke=bus.nwrite;
            return false;
        }
        return selfPowered==bus.external && totalMa<=limit;
    }
    uint64_t nowMs() const { return reversed && bus.passes ? 0 : baseMs+bus.elapsed/1000; }
    bool more() {
        // The companion fixture spans a 30 s PAN expiry at 4 ms/poll.
        if (longRun) { assert(++bus.passes<10000); return true; }
        assert(++bus.passes<2000);
        return nowMs()<baseMs+680;
    }
};
// SM8550 board owner. The PMIC reports a stable source with VBUS_DETECT
// clear on the bus-powered unit. Only explicit USB2 HID may use that
// combination, with the separate, fresh and live power measurements.
struct Handset : InputHub {
    nx_host_path::Evidence before{},after{};
    nx_port_live::Status pins{};
    nx_battery::Reading battery{6,87,0,2,8350000,-372000,306,90,93};
    nx_battery::UsbInput::View input{nx_battery::UsbInput::View::Ready,2,0,5084000,0,98};
    bool locked=false,permitHost=true,permitPower=true,flipOnExit=false;
    unsigned duration=0,heartbeatCount=0,failAt=0,insertAt=0;
    bool insertedLate=false;
    void delayUs(unsigned us) {
        if (!duration || !handoff) { InputHub::delayUs(us); return; }
        assert(lease && us && us<=10000);
        elapsed+=us;
        assert(elapsed<(duration+1000)*1000);
    }
    static int pulse(Handset &bus,unsigned count,unsigned keys,unsigned mouse) {
        assert(bus.running && !bus.locked && bus.handoff && (count || bus.insertAt) && count<=2);
        if (bus.insertAt && !bus.insertedLate) {
            assert(!count && !keys && !mouse && !bus.children.interrupts);
            if (bus.elapsed/1000>=bus.insertAt) {
                bus.insertedLate=true;
                bus.children.attach(1,hid::Keyboard,hid::Low);
                bus.children.attach(2,hid::Mouse,hid::Full);
                bus.children.device[1].packet(0x81,8,2,0,4);
                bus.children.device[2].packet(0x82,3,1,11,0xf9);
            }
        }
        ++bus.heartbeatCount;
        if (bus.elapsed/1000>=bus.duration) {
            assert(keys==1 && mouse==1);
            return 2;
        }
        if (bus.failAt && bus.elapsed/1000>=bus.failAt) {
            if (bus.failAt==3000) return -1;
            if (bus.failAt==3500) bus.elapsed+=500000;
        }
        return 1;
    }
    unsigned maps=0,reads=0,checks=0,revoke=0,cut=0,clockBase=100;
    Handset(bool source,unsigned flip,bool pinC=false,bool monitor=false,unsigned ticket=1)
        :InputHub(64,source?upstream::Defect::BusPowered:upstream::Defect::None,monitor?9:ticket) {
        before.pan={nx_alt::Subscription::Listening,nx_alt::Subscription::None,0,0,false};
        before.alt.listening=true;
        if (pinC) {
            // A powered dock assigned DP pin C (four lanes), HPD low.
            // Reproduce the three acknowledged PANs before the later GET.
            assert(!source);
            clockBase=50000;
            uint8_t notice[32]={12,128,0,0,2,0,0,0,0x16,0,1,255,0,uint8_t(flip),2};
            notice[20]=3;
            for (unsigned i=0;i<3;++i) assert(before.alt.observe(notice,sizeof notice,clockBase-12+i));
            before.pan.notices=before.pan.confirmed=3;
        }
        const auto status=source?nx_otg::sourceWord:pinC?0x406b0000u:0x402b0000u;
        const auto gen=uint32_t(cfg.generation);
        before.port={nx_ucsi::View::Ready,gen,status,0x110,0,clockBase-4};
        before.port.events={true,true,1,6,6,status|0x5804,gen};
        before.port.contract={gen,0,0};
        after=before;
        pins=nx_port_live::connectedSample([&](uint32_t *g,uint32_t *s) {
            *g=gen;*s=status;return true;
        },[&] {
            return nx_port_live::withDirection([&](unsigned off){return off?flip:1u;},[&] {
                return nx_port_live::decode({2,0x5147,0x02ae,2,source?0u:2u,source?0xb9u:pinC?0x19u:0x39u,
                                             (source?0xc9u:0xa9u)|(flip<<1)},source?8:0);
            });
        },false);
        pins.repeater={"host",0x0b0e,0x80,0x80,0x40,0x40,nx_eusb2::mainline,true};
        cc=pins.contact();
        assert(cc.valid && cc.status==status && cc.generation==gen && bool((cc.misc>>1)&1)==bool(flip));
        assert(nx_otg::sourceContact(before,pins,after,nowMs())==source);
        if (source) assert(!cc.matchesAttachment(gen,status,flip));
        else assert(nx_host_path::assess(before,pins,after,nowMs()).usb2);
        if (monitor) {
            assert(pinC && !source);
            before.alt.hpd=1;
            before.port.trace.cci=0x20000000;
            before.port.events.lastGen=7;
            before.port.events.capGen=2;
            before.port.events.lastStatus=0x406b0a44;
            before.port.contract={gen,0x1304b12c,2};
            after=before;
            assert(nx_display_usb::inputContact(before,pins,after,nowMs()));
        } else if (pinC) {
            const auto &a=before.alt;
            const auto route=nx_qmp::Route::select(a,before.pan,before.port,false,nowMs());
            assert(a.events==3 && a.pin==3 && a.mux==2 && a.svid==0xff01 && !a.hpd && !a.irq);
            assert(cc.sm==0x19 && cc.sink==2 && cc.misc==(flip?0xab:0xa9));
            assert(route.consistent() && route.mode==nx_qmp::Mode::Dp4 && route.lanes()==4);
            assert(route.reverse==bool(flip) && route.data==nx_qmp::Data::Host && !route.source);
            assert(!route.usb3() && !nx_host_path::assess(before,pins,after,nowMs()).usb3);
        }
    }
    bool hostHeld(Window w,const Config &c,Reservation where) {
        return permitHost && where.slot==1 && where.bank==2 && owned(w,c);
    }
    bool lockStream() {
        assert(!locked && !running);
        ++maps;locked=true;return true;
    }
    void unlockStream() { assert(locked);locked=false; }
    uint64_t nowMs() const { return clockBase+elapsed/1000; }
    bool changeWhileChecking=false;
    bool evidence(nx_host_path::Evidence &out,uint64_t &stamp) {
        assert(!locked && !running);
        out=reads++<(changeWhileChecking?1u:2u)?before:after;
        stamp=nowMs();return true;
    }
    bool varySinkSm=false;
    bool contact(nx_port_live::Status &out) {
        assert(!locked && !running);
        out=pins;
        if (varySinkSm && reads>=2) out.raw.sm=0x39;
        if (flipOnExit && bells) out.pin11^=1;
        return true;
    }
    bool pdSinkHeld(uint64_t generation,const nx_host_path::Evidence &e,const nx_qmp::Contact &c) {
        assert(!locked && generation==cfg.generation && e.port.generation==generation);
        assert(c.status==e.port.status && c.generation==generation && c.misc==cc.misc);
        ++checks;
        if (revoke && nowMs()>=revoke) {
            if (!cut) cut=nwrite;
            permitPower=false;
        }
        if (!external && (nx_otg::inspect(e.port,input,battery,nowMs())!=nx_otg::Observation::Near5V ||
            input.uv<4750000 || input.uv>5250000)) return false;
        return permitPower && cable;
    }
    bool qmpHeld(uint64_t,const nx_qmp::Route &,Link) { assert(false);return false; }
    bool readPhysical(uint64_t pa,uint32_t &v) {
        assert(!locked && pa>=0xa600000 && pa<0xa700000);
        const auto off=unsigned(pa-0xa600000);
        if (off<0x8000) return load32(off,v);
        assert(!running);
        switch (off) {
        case 0xc120:v=0x33313130;break;
        case 0xc140:v=0x4020400a;break;
        case 0xc110:v=0x1000;break;
        case 0xc118:v=1;break;
        case 0xf8808:v=13;break;
        case 0xc200:case 0xf8810:case 0xf8830:v=0;break;
        default:assert(false);return false;
        }
        return true;
    }
    bool writeHost(uint64_t pa,uint32_t value) {
        assert(!locked && pa>=0xa600000 && pa<0xa608000);
        if (!permitPower) assert(pa==0xa600000+op && !value);
        return store32(unsigned(pa-0xa600000),value);
    }
    Report trial(bool source,Wiring wiring=Wiring::UtmiOnly,Link link=Link::Usb2,bool normal=false,bool screen=false,bool quiet=false,bool outlets=false) {
        Worker worker{*this};
        worker.baseMs=clockBase;
        worker.longRun=duration!=0;
        BoardHost board(*this,static_cast<WireIo &>(*this),stream,{1,2},window,cfg,link,wiring);
        if (duration) board.onInput(pulse);
        if (outlets) board.externalOutlets();
        auto result=quiet?board.runDataHid(worker):screen?board.runScreenHid(worker):
            normal?board.run():board.runHid(worker,source);
        assert(!locked && !running && writes==15);
        if (result.touched) {
            auto count=nread+nwrite;
            assert(board.runHid(worker,source).result==Result::Refused && count==nread+nwrite);
            assert(result.halted && maps==2);
            if (bells) order.finish(handoff?children.consumed:event);
            else assert(result.result==Result::Changed && order.index==11 && !order.high &&
                        !event && !order.completed);
        }
        return result;
    }
    void refuse(bool source=true,Wiring wiring=Wiring::UtmiOnly,Link link=Link::Usb2,bool normal=false) {
        const auto r=trial(source,wiring,link,normal);
        assert(r.result==Result::Refused && !r.touched && !r.inputs);
        assert(!nread && !nwrite && !bells && !handoff && !sets && !children.interrupts);
    }
};
// The two sides share an insertion, xHC, command ring and ERDP. The
// SS half accepts no SET_CONFIGURATION. Only the HS side has a TT.
struct Dual : Handset {
    enum Fault { None, Disconnect, SsChange, SsLate, SsOvercurrent, Missing, WrongSlot,
                 LateTd, LateCommand, Weak, NoSsPower, NotHub, Unplug, Obsolete, ChangeAtExit, LostClock };
    Fault issue=None;
    unsigned checks3=0,ssCalls=0;
    bool qualified=false;
    Dual(unsigned id,unsigned flipped,Fault f=None,bool explicitUsb=false)
        :Handset(false,flipped,false,false,8),issue(f) {
        before.port.trace.cci=0x20000000;
        before.port.events.capGen=2;
        before.port.events.lastGen=6;
        before.port.contract={8,0x1304b12c,2};
        if (explicitUsb) {
            uint8_t usb[32]={12,128,0,0,2,0,0,0,0x16,0,0,0,0,uint8_t(flipped),1};
            assert(before.alt.observe(usb,sizeof usb,clockBase-10));
            before.pan.notices=before.pan.confirmed=1;
        }
        after=before;
        assert(nx_pipe::contact(before,pins,after,nowMs()));
        usb3=addressedBos=true; speed=id; root=2;
        selected=port2; companion=port1;
        reg(selected)=0x20203|(id<<10);
        reg(companion)=issue==Missing?0x200:0x202e1;
        if (issue==Obsolete) ++before.pan.notices;
        if (issue==ChangeAtExit) after.port.contract.bc=1;
    }
    bool qmpHeld(uint64_t g,const nx_qmp::Route &r,Link link) {
        assert(g==8 && !locked && link==Link::Usb3);
        if (before.pan.notices) {
            assert(r.mode==nx_qmp::Mode::Usb3 && r.data==nx_qmp::Data::Host && !r.source &&
                   r.reverse==bool(pins.pin11) && cc.matches(r));
        } else assert(r==nx_qmp::Route{});
        ++checks3;
        return !(issue==LostClock && resets);
    }
    bool readPhysical(uint64_t pa,uint32_t &v) {
        if (pa==0xa60c14c) {v=2; return true;}
        if (pa==0xa6f8808) {v=4; return true;}
        if (pa==0xa60c2c0) {v=0; return true;}
        return Handset::readPhysical(pa,v);
    }
    bool writeHost(uint64_t pa,uint32_t v) {
        const unsigned off=unsigned(pa-0xa600000);
        if (issue==LostClock && resets) assert(off==op && !v);
        if (!afterSuper) {
            order.observe(off,v,barriers,5);
            if (off==op && v) return startController();
            const bool ok=upstream::Bus::store32(off,v);
            ssCalls=bells;
            if (issue==NoSsPower && off==db+4 && bells>=5 && bells<=6) data[buffer+7]=0x80;
            if (issue==NotHub && off==db+4 && bells==4) { data[buffer+4]=8;fault=upstream::notHub; }
            if (off==db && bells==9 && issue==LateCommand)
                mem.put(events+16*(event-1),iova(commands+16));
            if (off==ir+28 && bells==9) {
                assert(!active && !sets && reg(ir+24)==iova(events+event*16));
                assert(event==11 && !resets && reg(port2)==(0x203|(speed<<10)));
                for (unsigned i=0;i<256;++i) assert(!data[buffer+i]);
                qualified=true;
                afterSuper=true; usb3=addressedBos=false; root=1; speed=3;
                selected=port1; companion=port2;
                bells=1; // the common NOOP isn't repeated
                nextCmd=0x3060; offset=0x5180;
                if (issue==Disconnect) reg(port2)&=~1u;
                if (issue==SsChange) reg(port2)|=1u<<17;
                if (issue==SsOvercurrent) reg(port2)|=8;
                if (issue==WrongSlot) fault=upstream::badSlot;
            }
            return ok;
        }
        assert(qualified && off!=port2);
        if (off==db && bells==1) {
            // Previous SS context may not leak into the HS Address Device.
            for (unsigned i=0;i<32*stride;i+=4) assert(!mem.get(outCtx+i));
        }
        const bool ok=Handset::writeHost(pa,v);
        if (off==db+4 && bells==4 && issue==LateTd) mem.put(events+16*(event-1),iova(control+32));
        if (off==db+4 && issue==Weak && bells>=5 && bells<=6) data[buffer+7]=0x80;
        if (issue==SsLate && sets) reg(port2)|=1u<<17;
        if (issue==Unplug && handoff && children.interrupts) reg(port2)=0x200;
        return ok;
    }
    void exercise(unsigned id,unsigned hold=0) {
        duration=hold;
        Worker worker{*this}; worker.baseMs=clockBase; worker.longRun=hold!=0;
        BoardHost board(*this,static_cast<WireIo &>(*this),stream,{1,2},window,cfg,
                        Link::Usb3,Wiring::InheritedPipe);
        reports.clear();
        assert(!board.runHid(worker,false).touched);
        auto renew=[](Dual &b,unsigned n,unsigned k,unsigned m){return Handset::pulse(b,n,k,m);};
        const auto r=board.runCompanionHid(worker,hold?+renew:nullptr);
        assert(!running && !locked && !board.runCompanionHid(worker).touched);
        if (issue==Obsolete) {
            assert(!r.touched && !nwrite && !checks3);
            return;
        }
        assert(r.touched && r.halted && checks3 && maps==2);
        if (issue!=None) {
            assert(!r.linkMbps && !r.companionMbps && r.result!=Result::Hub);
            if (issue==Disconnect || issue==SsChange || issue==SsOvercurrent || issue==Missing ||
                issue==LateCommand || issue==NoSsPower || issue==NotHub)
                assert(!resets && !sets && !handoff);
            if (issue==LateTd || issue==WrongSlot) assert(r.result==Result::Unexpected);
            if (issue==SsLate || issue==Unplug) assert(r.configurationUnresolved);
            if (issue==ChangeAtExit) assert(disabled && !r.configurationUnresolved);
            return;
        }
        assert(r.result==Result::Hub && r.companionMbps==mbps(id) && r.linkMbps==480 &&
               !r.configurationUnresolved && r.inputs==2 && !r.inputError && r.config.number==3);
        assert(qualified && ssCalls==9 && sets==1 && releases==1 && resets==1 && handoff && disabled);
        assert(r.completions==22 && unsigned(r.step)==25);
        if (hold) assert(heartbeatCount>800 && elapsed>=hold*1000);
        assert(r.keyboardReports==1 && r.mouseReports==1 && reports.size()==4);
        assert(children.consumed==children.produced && children.closes==2);
        order.finish(children.consumed);
    }
};
static void dualDock() {
    for (unsigned speed:{4u,5u}) Dual(speed,0).exercise(speed,8500);
    for (unsigned speed:{4u,5u}) for (unsigned flip:{0u,1u}) {
        Dual(speed,flip,Dual::None,true).exercise(speed,32500);
        for (auto issue:{Dual::SsLate,Dual::Unplug,Dual::Obsolete,Dual::LostClock})
            Dual(speed,flip,issue,true).exercise(speed);
    }
    for (unsigned speed:{4u,5u}) for (unsigned flip:{0u,1u})
        for (unsigned issue=0;issue<=Dual::LostClock;++issue)
            Dual(speed,flip,Dual::Fault(issue)).exercise(speed);
}
static void streamedInput() {
    for (unsigned flip=0;flip<=1;++flip) for (unsigned mode=0;mode<5;++mode) {
        Handset b(false,flip,true,true);
        b.before.alt.received=b.before.port.sampled-30000;
        b.before.alt.hpd=0;
        b.after=b.before;
        b.varySinkSm=true;
        b.duration=12500;
        if (mode==1) b.failAt=3000;
        if (mode==2) b.failAt=3500;
        if (mode==3) b.revoke=b.clockBase+5500;
        if (mode==4) {
            b.insertAt=3500;
            b.children.unplug(1); b.children.unplug(2);
        }
        reports.clear();
        const auto r=b.trial(false,Wiring::UtmiOnly,Link::Usb2,false,false,true);
        assert(b.heartbeatCount>500 && r.touched && r.halted && liveObjects==1);
        assert(reports.size()==4 && reports[2]==std::vector<uint8_t>(8) &&
               reports[3]==std::vector<uint8_t>(3));
        if (!mode || mode==4) {
            assert(b.insertedLate==(mode==4));
            assert(r.result==Result::Hub && r.linkMbps==480 && r.inputs==2);
            assert(!r.configurationUnresolved && b.disabled && b.releases==1);
            assert(b.elapsed>=12500000 && b.children.consumed>512);
        } else {
            assert(r.result==Result::Changed && !r.linkMbps && b.elapsed<6000000);
            if (mode==3) assert(b.cut && b.nwrite==b.cut+1);
        }
    }
}
static void switched() {
    for (unsigned flip=0;flip<=1;++flip) for (unsigned mode=0;mode<=5;++mode) {
        const bool screen=mode==1 || mode==2;
        const bool quiet=mode==2;
        const bool source=mode==3;
        Handset b(source,flip,screen,screen);
        if (quiet) {
            b.before.alt.received=b.before.port.sampled-30000;
            b.after=b.before;
        }
        b.children.inserted[2]=b.children.changes[2]=0;
        if (mode==4) b.children.latchFault=1;
        reports.clear();
        const auto r=b.trial(source,Wiring::UtmiOnly,Link::Usb2,false,screen,quiet,mode!=5);
        if (mode<3) {
            assert(r.result==Result::Hub && r.halted && r.inputs==2 && r.mouseReports==1);
            assert(b.children.enabledOutlets==4 && b.children.restoredOutlets==4);
            assert(r.trace.issued==4 && !r.trace.raised && !r.configurationUnresolved);
        } else if (source) {
            assert(r.result==Result::Refused && !r.touched && !b.sets && !b.children.enabledOutlets);
        } else if (mode==4) {
            assert(r.result==Result::Changed && r.halted && !r.inputs && r.configurationUnresolved);
            assert(r.trace.raised==4 && !b.children.restoredOutlets && !b.releases);
        } else {
            assert(r.result==Result::Hub && r.inputs==1 && !r.mouseReports);
            assert(!b.children.enabledOutlets && !r.trace.issued);
        }
        assert(liveObjects==1);
    }
}
static void quietDock() {
    for (unsigned flip=0;flip<2;++flip) for (unsigned mode=0;mode<=15;++mode) {
        Handset b(false,flip,true,true);
        auto &p=b.before.port;
        auto &a=b.before.alt;
        a.received=p.sampled-30000;
        a.hpd=mode==1;
        b.after=b.before;
        switch (mode) {
            case 2: ++a.received; break; // not a full quiet interval
            case 3: a.irq=1; break;
            case 4: a.withdraw(nx_alt::Sample::Change);break;
            case 5: a.withdraw(nx_alt::Sample::Frame);break;
            case 6: p.contract.rdo&=~(1u<<25);break; // USB communications not advertised
            case 7: p.contract.rdo|=1u<<31;break;
            case 8: p.status|=2;break;
            case 9: b.before.pan.waiting=true;break;
            case 10: b.pins.pin11^=1;break;
            case 11: b.pins.raw.misc|=0x10;break;
            case 12: b.pins.raw.misc|=0x04;break;
            case 13: ++b.after.port.contract.rdo;break;
            case 14: ++b.after.alt.events;break;
            case 15: ++b.after.pan.notices; ++b.after.pan.confirmed;break;
        }
        reports.clear();
        const auto r=b.trial(false,Wiring::UtmiOnly,Link::Usb2,false,false,true);
        if (mode<2) {
            assert(r.result==Result::Hub && r.halted && r.linkMbps==480 && r.inputs==2);
            assert(r.keyboardReports==1 && r.mouseReports==1 && reports.size()==4);
            assert(!r.configurationUnresolved && b.disabled && b.releases==1);
        } else if (mode<13) {
            assert(r.result==Result::Refused && !r.touched && !b.nwrite && !b.sets && reports.empty());
        } else {
            assert(r.halted && r.result==Result::Changed && !r.linkMbps && !r.config.number);
        }
        assert(liveObjects==1);
    }
}
static void fourLaneDock() {
    for (unsigned flip=0;flip<2;++flip) {
        for (unsigned fault=0;fault<8;++fault) {
            Handset b(false,flip,true,true);
            b.before.alt.mux=3;b.before.alt.pin=4;
            if (fault==1) b.before.alt.orientation^=1;
            if (fault==2) b.before.alt.irq=1;
            if (fault==3) b.before.port.contract.rdo^=1u<<25;
            if (fault==4) b.before.alt.pin=3;
            b.changeWhileChecking=fault==7;
            if (fault!=5 && fault!=7) b.after=b.before;
            reports.clear();
            const auto r=b.trial(false,Wiring::UtmiOnly,fault==6?Link::Usb3:Link::Usb2,false,true);
            if (fault==5) {
                // The assignment changed after halt, before final re-read.
                assert(r.result==Result::Changed && r.touched && r.halted && !r.linkMbps && !r.config.number);
                continue;
            }
            if (fault) {
                assert(r.result==Result::Refused && !r.touched && !b.nread && !b.nwrite);
                continue;
            }
            assert(r.result==Result::Hub && r.halted && r.inputs==2 && r.linkMbps==480);
            assert(r.keyboardReports==1 && r.mouseReports==1 && reports.size()==4);
            assert(!r.configurationUnresolved && b.disabled && b.releases==1);
        }
        {
            Handset b(false,flip,true);
            reports.clear();
            const auto r=b.trial(false);
            assert(r.result==Result::Hub && r.halted && r.linkMbps==480 && r.inputs==2);
            assert(r.keyboardReports==1 && r.mouseReports==1 && reports.size()==4);
            assert(!r.configurationUnresolved && b.disabled && b.releases==1);
        }
        {
            Handset b(false,flip,true,true);
            reports.clear();
            const auto r=b.trial(false,Wiring::UtmiOnly,Link::Usb2,false,true);
            assert(r.result==Result::Hub && r.halted && r.inputs==2 && r.linkMbps==480);
            assert(r.keyboardReports==1 && r.mouseReports==1 && reports.size()==4);
            assert(!r.configurationUnresolved && b.disabled && b.releases==1);
        }
        Handset(false,flip,true,true).refuse(false);
        for (unsigned fault=0;fault<8;++fault) {
            Handset b(false,flip,true,true);
            switch (fault) {
                case 0:b.before.alt.hpd=0;break;
                case 1:b.before.alt.irq=1;break;
                case 2:b.before.alt.orientation^=1;break;
                case 3:b.before.alt.withdraw(nx_alt::Sample::Change);break;
                case 4:b.before.port.contract.rdo=0;break;
                case 5:b.before.pan.waiting=true;break;
            }
            const auto r=b.trial(false,fault==6?Wiring::Routed:Wiring::UtmiOnly,
                                 fault==7?Link::Usb3:Link::Usb2,false,true);
            assert(r.result==Result::Refused && !r.touched && !b.nread && !b.nwrite);
        }
        Handset(false,flip,true).refuse(true);
        Handset(false,flip,true).refuse(false,Wiring::UtmiOnly,Link::Usb3);
        Handset(false,flip,true).refuse(false,Wiring::Routed,Link::Usb3,true);
        for (unsigned fault=0;fault<12;++fault) {
            Handset b(false,flip,true);
            auto &a=b.before.alt;
            switch (fault) {
                case 0:a.hpd=1;break;
                case 1:a.irq=1;break;
                case 2:a.hpd=a.irq=1;break;
                case 3:a.irqChain=true;a.irqSince=a.received-1;break;
                case 4:a.received=b.nowMs()-nx_alt::Sample::freshnessMs;break;
                case 5:a.received=b.before.port.sampled;break;
                case 6:a.orientation^=1;break;
                case 7:a.pin=5;break;
                case 8:a.svid=0;break;
                case 9:--b.before.pan.confirmed;break;
                case 10:b.before.port.sampled=b.nowMs()-nx_ucsi::View::validMs;break;
                case 11:b.before.pending=true;break;
            }
            b.refuse(false);
        }
        {
            // HPD raised between the two board snapshots: the final
            // result must not certify an unchanged connection.
            Handset b(false,flip,true);
            b.after.alt.hpd=1;
            const auto r=b.trial(false);
            assert(r.halted && r.result==Result::Changed && !r.linkMbps && !r.config.number);
        }
        {
            // PAN ages out during the USB2 root-port debounce.
            Handset b(false,flip,true);
            b.before.alt.received=b.nowMs()-nx_alt::Sample::freshnessMs+50;
            const auto r=b.trial(false);
            assert(r.halted && r.result==Result::Changed && !r.linkMbps && !r.inputs);
            assert(!b.resets && !b.handoff && !b.sets);
        }
    }
    assert(liveObjects==1);
}
static void boards() {
    for (unsigned flip=0;flip<2;++flip) {
        for (bool source:{false,true}) {
            Handset b(source,flip);
            reports.clear();
            auto r=b.trial(source);
            assert(r.result==Result::Hub && r.inputs==2 && r.linkMbps==480);
            assert(r.keyboardReports==1 && r.mouseReports==1 && reports.size()==4);
            assert(b.checks && b.reads==4 && b.disabled && b.releases==1 && !r.configurationUnresolved);
        }
        Handset(false,flip).refuse(true);
        Handset(true,flip).refuse(false);
        Handset(true,flip).refuse(true,Wiring::Routed);
        Handset(true,flip).refuse(true,Wiring::UtmiOnly,Link::Usb3);
        Handset(true,flip).refuse(false,Wiring::UtmiOnly,Link::Usb2,true);
        for (unsigned fault=0;fault<18;++fault) {
            Handset b(true,flip);
            switch (fault) {
                case 0:b.pins.pin11^=1;break;
                case 1:b.pins.raw.misc|=4;break;
                case 2:b.pins.raw.misc|=0x10;break;
                case 3:b.pins.raw.misc|=0x20;break;
                case 4:b.before.port.contract.rdo=1;break;
                case 5:--b.before.port.events.confirmed;break;
                case 6:b.before.alt.hpd=1;break;
                case 7:b.before.pan.notices=b.before.pan.confirmed=1;break;
                case 8:b.pins.repeater.force=0;break;
                case 9:b.permitHost=false;break;
                case 10:b.permitPower=false;break;
                case 11:b.input.uv=4749999;break;
                case 12:b.input.uv=5250001;break;
                case 13:b.input.ua=1;break;
                case 14:b.input.sampled=b.before.port.sampled;break;
                case 15:b.battery.usb=1;break;
                case 16:b.before.pending=true;break;
                case 17:b.pins.src=4;break;
            }
            b.refuse();
        }
    }
    {
        Handset b(true,0);b.revoke=510;
        const auto r=b.trial(true);
        assert(r.result==Result::Changed && !r.linkMbps && r.inputs==2 && r.configurationUnresolved);
        assert(b.cut && b.nwrite==b.cut+1 && !b.disabled && !b.releases);
    }
    {
        Handset b(true,1);b.flipOnExit=true;
        const auto r=b.trial(true);
        assert(r.result==Result::Changed && !r.linkMbps && b.disabled && !r.config.number);
    }
    assert(liveObjects==1);
}
static Report run(InputHub &bus,Worker &worker) {
    Probe probe(bus,window,bus.cfg,bus.path,bus.cc,Link::Usb2);
    auto r=probe.runHid(worker);
    assert(!bus.running && !probe.run().touched);
    bus.order.finish(bus.handoff ? bus.children.consumed : bus.event);
    return r;
}
struct Compatibility : upstream::Dock {
    using upstream::Dock::Dock;
    PointerOrder order{};
    bool store32(unsigned off,uint32_t value) {
        order.observe(off,value,barriers,1);
        return Dock::store32(off,value);
    }
    void check() {
        Probe p(*this,window,cfg,path,cc,usb3?Link::Usb3:Link::Usb2);
        const auto r=p.runExternal({this,0x55010042,usb3?400u:100u,verify});
        assert(r.result==Result::Hub && r.halted && !r.inputs && !r.configurationUnresolved);
        assert(sets==1 && releases==1 && !active);
        order.finish(event);
    }
};
struct AddressOnly : upstream::Bus {
    using upstream::Bus::Bus;
    PointerOrder order{};
    bool store32(unsigned off,uint32_t value) {
        order.observe(off,value,barriers,1);
        return Bus::store32(off,value);
    }
    void check() {
        Probe p(*this,window,cfg,path,cc,usb3?Link::Usb3:Link::Usb2);
        const auto r=p.run();
        assert(r.result==Result::Hub && r.halted && r.completions==7 && !r.inputs && !active);
        order.finish(event);
    }
};
static void input(unsigned stride,upstream::Defect mode,unsigned settle) {
    InputHub bus(stride,mode);
    bus.settle=settle;
    Worker worker{bus};
    const auto ended=terminatedServices;
    reports.clear();
    auto r=run(bus,worker);
    assert(r.result==Result::Hub && r.halted && r.inputs==2 && r.linkMbps==480);
    assert(r.trace.portsc==0xe03 && r.trace.ports>=2 && (r.trace.powered&6)==6 &&
           (r.trace.connected&6)==6 && (r.trace.enabled&6)==6 && r.trace.code==1);
    assert(r.keyboardReports==1 && r.mouseReports==1);
    assert(!r.configurationUnresolved && !r.inputError && bus.peak==500 && bus.releases==1);
    assert(bus.handoff && bus.disabled && bus.children.assigned==2 && bus.children.closes==2);
    assert(bus.children.markedHub==1 && bus.children.configs==2 && bus.children.resets==2);
    assert(bus.children.consumed==bus.children.produced);
    assert(terminatedServices==ended+2 && liveObjects==1 && reports.size()==4);
    assert(reports[0]==std::vector<uint8_t>({2,0,4,0,0,0,0,0}));
    assert(reports[1]==std::vector<uint8_t>({1,11,0xf9}));
    assert(reports[2]==std::vector<uint8_t>(8) && reports[3]==std::vector<uint8_t>(3));
}
static void mixedInput(unsigned stride) {
    InputHub bus(stride,upstream::Defect::BusPowered);
    Worker worker{bus};
    auto &receiver=bus.children.device[1];
    receiver.initReceiver();
    receiver.packet(0x82,4,1,9,0xf9);
    bus.children.unplug(2);
    reports.clear();
    auto r=run(bus,worker);
    assert(r.result==Result::Hub && r.halted && r.inputs==2 && !r.inputError && !r.configurationUnresolved);
    assert(r.mouseReports==1 && !r.keyboardReports && receiver.features==3);
    assert(bus.children.assigned==1 && bus.children.configs==1 && bus.children.closes==1);
    assert(bus.releases==1 && bus.disabled && reports.size()==3 && liveObjects==1);
    assert(reports[0]==std::vector<uint8_t>({1,9,0xf9}));
    assert(reports[1]==std::vector<uint8_t>(3) && reports[2]==std::vector<uint8_t>(8));
}
static void cascadedInput(unsigned stride) {
    for (unsigned secondary:{1u,2u}) {
        InputHub bus(stride);
        Worker worker{bus};
        bus.children.secondHub(secondary,4,true);
        bus.children.attach(9,hid::Keyboard,hid::Low);
        bus.children.attach(12,hid::Mouse,hid::Full);
        bus.children.device[9].packet(0x81,8,2,0,5);
        auto &mouse=bus.children.device[12];
        mouse.wheel();
        mouse.packet(0x82,5,7,0x10,3);
        mouse.input[3]=0xf8;mouse.input[4]=1;
        reports.clear();
        const auto r=run(bus,worker);
        assert(r.result==Result::Hub && r.halted && r.inputs==3 && !r.inputError && !r.configurationUnresolved);
        assert(r.keyboardReports==secondary && r.mouseReports==3-secondary && r.trace.secondary==4);
        assert(r.trace.behind==2 && r.trace.wheels==1 && bus.children.markedDown==1);
        assert(bus.children.assigned==4 && bus.children.closes==4 && bus.peak<=500);
        assert(bus.disabled && bus.releases==1 && reports.size()==6 && liveObjects==1);
        assert(reports[1]==std::vector<uint8_t>({2,0,5,0,0,0,0,0}));
        assert(reports[2]==std::vector<uint8_t>({16,3,0xf8,1}));
        for (unsigned j=3;j<6;++j) for (auto v:reports[j]) assert(!v);
    }
}
static void wheelInput(unsigned stride) {
    for (unsigned failure=0;failure<4;++failure) {
        InputHub bus(stride,upstream::Defect::BusPowered);
        Worker worker{bus};
        auto &receiver=bus.children.device[1];
        receiver.initReceiver();
        receiver.wheel();
        receiver.packet(0x82,failure==2?4:5,failure==1?8:7,0x19,11);
        receiver.input[3]=0xe9;
        receiver.input[4]=failure==3?0x80:0xfe;
        bus.children.unplug(2);
        reports.clear();
        const auto r=run(bus,worker);
        assert(receiver.reportReads==1 && receiver.reportProtocols==1 && receiver.features==3);
        assert(r.halted && !r.keyboardReports && liveObjects==1);
        if (failure) {
            assert(r.inputError==unsigned(hid::Failure::Input) && !r.mouseReports);
            assert(reports.size()==2 && reports[0]==std::vector<uint8_t>(4));
        } else {
            assert(r.result==Result::Hub && r.inputs==2 && !r.inputError && !r.configurationUnresolved);
            assert(r.mouseReports==1 && bus.disabled && bus.releases==1);
            assert(reports.size()==3 && reports[0]==std::vector<uint8_t>({25,11,0xe9,0xfe}));
            assert(reports[1]==std::vector<uint8_t>(4));
        }
        assert(reports.back()==std::vector<uint8_t>(8));
    }
}
static void idle() {
    for (unsigned mode=0;mode<3;++mode) {
        InputHub bus(64);
        Worker worker{bus};
        // Selecting boot protocol does not generate an input. Detaching
        // each endpoint does synthesize an all-up report in the sink.
        if (!(mode&1)) bus.children.device[1].ep=0;
        if (!(mode&2)) bus.children.device[2].ep=0;
        reports.clear();
        auto r=run(bus,worker);
        assert(r.result==Result::Hub && r.halted && r.inputs==2 && !r.inputError);
        assert(r.keyboardReports==(mode&1) && r.mouseReports==(mode>>1));
        assert(reports.size()==(mode?3u:2u) && liveObjects==1);
    }
}
static void rejected() {
    using upstream::Defect;
    reports.clear();
    for (auto fault:{Defect::AlreadySet,Defect::BadContext,Defect::LostPower,Defect::BadConfig,
                     Defect::HubOcp,Defect::WrongType,Defect::BadStatus}) {
        InputHub bus(64,fault);
        Worker worker{bus};
        const auto r=run(bus,worker);
        assert(r.result!=Result::Hub && r.halted && !r.inputs && !bus.handoff);
        assert(r.configurationUnresolved==bool(bus.sets));
    }
    {
        InputHub bus(32);
        Worker worker{bus};
        worker.limit=499;
        auto r=run(bus,worker);
        assert(r.halted && r.result==Result::Power && !bus.sets && !bus.handoff);
    }
    {
        InputHub bus(32);
        Worker worker{bus};
        worker.reversed=true;
        auto r=run(bus,worker);
        assert(r.halted && r.result!=Result::Hub && bus.handoff && !r.inputs);
        assert(!bus.children.resets && !bus.releases);
    }
    {
        InputHub bus(32);
        Worker worker{bus};
        bus.dirty=true;
        auto r=run(bus,worker);
        assert(r.halted && r.result==Result::Configuration && !bus.handoff);
        assert(r.configurationUnresolved && !bus.releases);
    }
    {
        InputHub bus(64);
        Worker worker{bus};
        bus.settle=255;bus.dropDuringSettle=true;
        auto r=run(bus,worker);
        assert(r.halted && r.result==Result::Changed && r.configurationUnresolved);
        assert(!bus.handoff && bus.settled<=10000 && !bus.releases);
    }
    {
        InputHub bus(64,Defect::BusPowered);
        Worker worker{bus};
        bus.ports=5;
        auto r=run(bus,worker);
        assert(r.result==Result::Power && r.halted && !bus.handoff && !r.inputs);
    }
    for (bool composite:{false,true}) {
        InputHub bus(64,Defect::BusPowered);
        Worker worker{bus};
        if (composite) bus.children.device[1].initReceiver();
        bus.children.device[1].cfg[8]=51; // 102 mA on a 100 mA port, including unbound interfaces
        auto r=run(bus,worker);
        assert(r.halted && r.result!=Result::Hub && bus.handoff && !r.inputs);
        assert(!bus.children.configs && !bus.children.device[1].features);
    }
    assert(reports.empty() && liveObjects==1);
    {
        InputHub bus(64);
        Worker worker{bus};
        worker.revokeMs=400;
        const auto ended=terminatedServices;
        auto r=run(bus,worker);
        assert(r.halted && r.result!=Result::Hub && r.inputs==2 && r.configurationUnresolved);
        assert(r.keyboardReports==1 && r.mouseReports==1);
        assert(!bus.disabled && !bus.releases && bus.atRevoke && bus.nwrite==bus.atRevoke+1);
        assert(liveObjects==1 && terminatedServices==ended+2 && reports.size()==4);
        assert(reports[2]==std::vector<uint8_t>(8) && reports[3]==std::vector<uint8_t>(3));
    }
}
#include "nx729j_hid_root.inc"
int main() {
    IOService provider;
    nx_usb_hid_ready(&provider);
    dualDock();
    for (auto stride:{32u,64u}) {
        for (unsigned speed=3;speed<=5;++speed) {
            AddressOnly(upstream::ok,speed,false,stride).check();
            Compatibility(speed,3,upstream::Defect::None,stride).check();
        }
        input(stride,upstream::Defect::None,5);
        input(stride,upstream::Defect::BusPowered,25);
        mixedInput(stride);
        wheelInput(stride);
        cascadedInput(stride);
        // The descriptor permits a local supply, but currently has none.
        input(stride,upstream::Defect::NoPower,19);
    }
    idle();
    rejected();
    boards();
    fourLaneDock();
    quietDock();
    switched();
    streamedInput();
    directRootTests();
    return 0;
}
