// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real xHC event and transfer rings for both host and HID board models.
#pragma once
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
