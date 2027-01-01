// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_dpu_board.h"

using namespace model;
using Dpu=nx_dpu::Plane<Screen>;
static nx_dpu::Storage pool{};
static Scratch scratch{};
static TxBank tx{};
static VideoBank video{};
static nx_dp_aux::Report result{};
static nx_dpu::Report plane{};
static bool run(Screen &hw,bool reverse=false) {
    auto route=target(reverse);
    route.lanes=hw.wire.assigned;
    if (!Probe<Screen>(hw,result).run(route,1,true,{},scratch)) return false;
    const auto before=result.before;
    nx_dpu::Report pre{};
    Dpu check(hw,pool,pre);
    if (!check.inspect()) return false;
    assert(!hw.writes && !hw.stores && !hw.mem && !check.feed().valid() && pre.phase==pre.Idle);
    plane={};
    Dpu source(hw,pool,plane);
    assert(source.inspect(&pre.info));
    auto feed=source.feed();
    assert(feed.valid() && !Probe<Screen>(hw,result).run(route,2,false,before,scratch,&tx,nullptr,0,nullptr,&feed));
    assert(!hw.writes && !hw.stores);
    bool ok=Probe<Screen>(hw,result).run(route,2,false,before,scratch,&tx,&video,0,nullptr,&feed);
    if (plane.retained || plane.released) {
        assert(!source.feed().valid());
        assert(feed.end(feed.context)==plane.released);
    }
    return ok;
}
int main() {
    assert(!readable(ctl+0x12c) && !readable(ctl+0x130) && !readable(ctl+3) &&
           !writable(dma+0x70) && !writable(mdp+0x14) && !writable(intf+0x125c));
    for (unsigned i=0;i<12;++i) {
        Screen hw(i&1,i&2,i>=4);
        if (i>=8) hw.wire.hbr(i&1?10:30);
        if (i&1) hw.reg(intf+0x25c)=i&2 ? 0 : 15;
        if (i&2) hw.reg(intf+0xac)=0xfffffff0;
        Screen before=hw;
        assert(run(hw,i&1) && hw.restored(before));
        assert(plane.phase==plane.Done && plane.ticks==120 && plane.frames>=70 && plane.frames<=73);
        assert(plane.released && !plane.retained && !plane.active && plane.stores==hw.stores);
        assert(hw.maps==1 && hw.unmaps==1 && hw.release==1 && !result.dirty && result.restored &&
               result.video.sent && result.video.frames==60 && result.video.restored && result.video.idle);
        assert(result.link.width==(i&4?1280:1920) && result.link.lanes==(i>=4?2:4));
        assert(result.link.khz==(i>=8?270000:162000));
    }
    unsigned conflict[]={mdp,mdp+0x14,merge,merge+4,ctl+0x10,ctl+0x18,ctl+0x30,ctl+0xa0,
                         ctl+0x24,ctl+0x134,ctl+0xfc,ctl+0xc8,0x180fc,0x180b8,0x180c8,
                         0x180e4,0x180f4,0x18010,0x18050,0x18080,0x180b0,dma+0x70,
                         intf,intf+0x26c,intf+0x25c,intf+0x125c,intf+0x225c,intf+0x325c};
    for (unsigned off:conflict) {
        Screen hw;
        hw.reg(off)=off==mdp+0x14 ? underflow : off==mdp?0x90100000 :
                    off==0x180fc ? 16 : off==0x180e4 || off>intf+0x26c ? 4 : 1;
        assert(!run(hw) && !hw.stores && !hw.mem);
    }
    for (unsigned i=0;i<7;++i) {
        Screen hw;
        nx_dpu::Report a{},b{};
        assert(Dpu(hw,pool,a).inspect());
        if (i==0) hw.provider=0xdead0001;
        if (i==1) hw.provider=0xdead0002;
        if (i==2) hw.reg(0x160f4)=0;
        if (i==3) hw.reg(0x160f4)=4;
        if (i==4) hw.reg(intf+0x25c)=0;
        if (i==5) hw.provider++;
        if (i==6) hw.power=false;
        assert(!Dpu(hw,pool,b).inspect(&a.info) && !hw.stores && !hw.mem);
    }
    for (unsigned i=1;i<=26;++i) {
        Screen hw;
        Screen before=hw;
        hw.fault=i;
        assert(!run(hw) && !result.sink.edid);
        const bool pin=i==10 || i==11 || i==13 || i==14 || (i>=18 && i<=24 && i!=19);
        const bool disconnected=i==19 || i==25 || i==26;
        assert(result.dirty==(pin || disconnected) && plane.retained==pin && plane.released!=pin);
        if (disconnected) assert(result.link.pending && !hw.fetching);
        if (pin) assert(!hw.shutdowns && hw.mem);
        else assert(hw.restored(before));
        if (i==23) assert(plane.reg==nx_dpu::base+dma+0x14 && !plane.value);
    }
    Screen good(false,true,true);
    assert(run(good));
    for (unsigned i=1;i<=good.stores;++i) {
        for (unsigned kind=0;kind<3;++kind) {
            Screen hw(false,true,true);
            Screen before=hw;
            if (!kind) hw.droppedAt=i;
            if (kind==1) hw.uncertainAt=i;
            if (kind==2) hw.cutAt=i;
            assert(!run(hw) && !result.sink.edid);
            if (plane.retained) assert(!hw.shutdowns && hw.mem && hw.mapped && result.dirty);
            else assert(plane.released && hw.restored(before));
            if (kind==2) assert(hw.stores==i && plane.retained);
        }
    }
    for (unsigned i=1;i<=8;++i) {
        Screen hw;
        hw.videoFault=i;
        assert(!run(hw) && !hw.mem && !hw.fetching && !hw.mapped && !result.sink.edid);
    }
}
