// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_aux_board.h"
using namespace model;
using namespace nx_dp_aux;
int main() {
    unsigned valid=0;
    for (const auto &code:nx_dp_mode::codes) {
        chart::Plan plan{};
        const bool hd=code.vic==16 || code.vic==31;
        const bool sd=code.vic==4 || code.vic==19;
        assert(plan.select(code.timing,2,270000)==hd);
        assert(plan.select(code.timing,2,162000)==sd);
        assert(!plan.select(code.timing,2,540000) && !plan.select(code.timing,4,270000));
        assert(!plan.select(code.timing,1,270000) && !plan.select(code.timing,2,0));
        if (hd) {
            assert(plan.select(code.timing,2,270000) && plan.m==11 && plan.d==65335 && plan.n==65346);
            assert(plan.nvid==32700 && plan.mvid==17985 && plan.tu>=31 && plan.tu<=63);
        }
        if (plan.select(code.timing)) {
            ++valid;
            assert(code.vic==4 || code.vic==16 || code.vic==19 || code.vic==31);
            assert(plan.endX-plan.hstart+1==code.timing.h_active);
            assert(plan.ht*plan.vt*code.timing.refresh_hz==code.timing.pixel_clock_khz*1000u);
            assert(plan.tu>=31 && plan.tu<=63);
        }
    }
    assert(valid==4);
    Scratch tmp{}; TxBank tx{}; VideoBank fields{};Report r{};
    for (unsigned i=0;i<48;++i) {
        Board hw(i&1,i&2);
        hw.prepareChart();
        hw.split();
        if (i>=16) hw.wire.hbr(i&1?10:i&2?20:30);
        if (i>=32) {
            hw.wire.image[135]=31;
            AuxWire::checksum(hw.wire.image+128);
        }
        if (i&4) hw.wire.lanes=2;
        hw.wire.laneCtrl[5]=1; hw.wire.laneCtrl[6]=2;
        hw.wire.channel=(i&8)?AuxWire::Weak:AuxWire::Clean;
        auto assignment=target(i&1);
        assignment.lanes=2;
        auto copy=hw;
        assert(Probe<Board>(hw,r).run(assignment,10,true,{},tmp));
        const auto prior=r.before;
        assert(prior.count==2 && !hw.writes);
        assert(!Probe<Board>(hw,r).run(target(i&1),11,false,prior,tmp,&tx,&fields) && !hw.writes);
        assert(Probe<Board>(hw,r).run(assignment,11,false,prior,tmp,&tx,&fields));
        assert(r.link.lanes==2 && r.link.width==(i>=16?1920:1280) &&
               r.link.height==(i>=16?1080:720) && r.link.hz==(i>=32?50:60) &&
               r.link.khz==(i>=16?270000:162000) &&
               r.link.state==0x010077 && r.video.sent && r.video.restored && r.restored &&
               !r.dirty && hw.wire.laneCtrl[5]==1 && hw.wire.laneCtrl[6]==2 && hw.equals(copy));
    }
    for (unsigned i=0;i<4;++i) {
        Board hw(i&1,i&2);
        hw.prepareChart();
        Board copy=hw;
        assert(Probe<Board>(hw,r).run(target(i&1),10,true,{},tmp));
        const auto snapshot=r.before;
        assert(!Probe<Board>(hw,r).run(target(i&1),11,false,snapshot,tmp,nullptr,&fields));
        assert(Probe<Board>(hw,r).run(target(i&1),11,false,snapshot,tmp,&tx,&fields));
        assert(r.restored && !r.dirty && r.video.stage==Video::Stopped && r.link.stable &&
               r.video.sent && r.video.restored && r.video.ticks==120 && r.video.frames==60 &&
               r.video.idle && hw.pushes==1 && hw.wire.after==2 && !hw.running && hw.equals(copy));
    }
    for (unsigned i=0;i<8;++i) {
        Board hw(i&1,i&2);
        hw.prepareChart();hw.split();
        if (i) hw.wire.hbr();
        hw.wire.image[136]=16; // no lower mode, even on RBR-only sink
        AuxWire::checksum(hw.wire.image+128);
        if (i==1) hw.wire.fault=AuxWire::Changed;
        if (i==2) hw.wire.channel=AuxWire::DropClock;
        if (i==3) hw.wire.channel=AuxWire::Concurrent;
        if (i>=4) hw.faultTx=i-3;
        auto assignment=target(i&1);
        assignment.lanes=2;
        auto copy=hw;
        assert(Probe<Board>(hw,r).run(assignment,10,true,{},tmp));
        const auto prior=r.before;
        assert(!Probe<Board>(hw,r).run(assignment,11,false,prior,tmp,&tx,&fields));
        assert(!r.sink.width && (r.dirty || hw.equals(copy)));
        if (i<2) assert(!hw.wire.linkWrites && !hw.firstFrame && !hw.shutdowns);
        if (i==2) assert(!hw.firstFrame && hw.shutdowns==1 && !r.dirty);
    }
    Board baseline(true,true);
    baseline.prepareChart();
    assert(Probe<Board>(baseline,r).run(target(true),1,true,{},tmp));
    const auto prior=r.before;
    auto run=[&](Board &hw) {return Probe<Board>(hw,r).run(target(true),2,false,prior,tmp,&tx,&fields);};
    Board good=baseline;
    assert(run(good) && good.firstFrame && good.shutdowns==1 && good.since>=1200000);
    for (unsigned fault=1;fault<=8;++fault) {
        Board hw=baseline;
        hw.videoFault=fault;
        assert(!run(hw) && !r.sink.edid);
        if (fault==1 || fault==3 || fault==5) assert(r.dirty && !hw.shutdowns);
        else assert(!hw.running && hw.equals(baseline));
    }
    for (unsigned i=1;i<=good.writes;++i) {
        Board hw=baseline; hw.dropped=i;
        assert(!run(hw) && !r.sink.width && (r.dirty || hw.equals(baseline)));
        if (hw.running) assert(!hw.shutdowns && r.dirty);
    }
    for (unsigned i=good.firstFrame-48;i<=good.writes;++i) {
        Board hw=baseline; hw.lost=i;
        assert(!run(hw) && !r.sink.width && r.dirty && hw.writes==i);
    }
    for (unsigned i=1;i<=good.n;i+=5) {
        Board hw=baseline; hw.stale=i;
        assert(!run(hw) && !r.sink.edid && (r.dirty || hw.equals(baseline)));
    }
    const unsigned owner[]={chart::pixel,chart::pixel+4,chart::irq2,chart::p0,chart::p0+0x10,chart::p0+0x60,chart::p0+0x7c};
    for (auto pa:owner) {
        Board hw=baseline; hw.word(pa)=pa==chart::pixel+4 ? 0x201 : 1;
        assert(!run(hw) && !r.video.sent && !hw.firstFrame);
    }
    assert(!chart::allowed(chart::p0+0x7c) && !chart::allowed(rbr::link+4) &&
           !chart::allowed(rbr::link+0x40) && !chart::allowed(chart::pixel+20));
}
