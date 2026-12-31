// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_aux_board.h"
using namespace model;
using namespace nx_dp_aux;
int main() {
    Scratch tmp{};
    Report r{};
    TxBank bank{};
    for (unsigned i=0;i<16;++i) {
        const bool rev=i&1;
        Board b(rev,i&2,i&4,i&8);
        b.prepareLink();
        b.wire.channel=(i&4)?AuxWire::Weak:AuxWire::Clean;
        Board copy=b;
        assert(Probe<Board>(b,r).run(target(rev),1,true,{},tmp));
        const auto prior=r.before;
        assert(!Probe<Board>(b,r).run(target(rev),1,true,{},tmp,&bank) && !b.writes);
        assert(Probe<Board>(b,r).run(target(rev),2,false,prior,tmp,&bank));
        assert(b.equals(copy) && r.link.stage==LinkResult::Done && r.link.stable &&
               r.link.sourceRestored && r.link.receiverRestored && r.tx.switches==4 && b.shutdowns==1 &&
               r.restored && !r.dirty && r.tx.phase==TxStatus::Stopped && r.link.khz==162000);
    }
    Board b(true,true);
    b.prepareLink();
    assert(Probe<Board>(b,r).run(target(true),1,true,{},tmp));
    const auto snapshot=r.before;
    auto run=[&](Board &hw){return Probe<Board>(hw,r).run(target(true),2,false,snapshot,tmp,&bank);};
    Board ok=b;
    assert(run(ok) && ok.channelWrites>115 && !ok.wire.laneCtrl[2]);
    for (unsigned i=1;i<=6;++i) {
        Board hw=b;
        hw.faultTx=i;
        assert(!run(hw) && !r.sink.edid);
        if (i==4 || i==5) assert(r.dirty && !hw.shutdowns);
        else assert(r.restored && !r.dirty && hw.equals(b));
    }
    const unsigned registers[]={cc+0x805c,cc+0x8068,cc+0x8084,cc+0x80a0,rbr::root,rbr::root+4,
                                rbr::pll+0x1d0,rbr::pll+0x1f8,phy+0xe4};
    for (auto pa:registers) {
        Board hw=b;
        hw.word(pa)=pa==rbr::root+4 ? 0x101 : 1;
        Board prior=hw;
        assert(!run(hw) && !hw.shutdowns && !hw.wire.linkWrites && hw.equals(prior));
    }
    for (unsigned j=1;j<=ok.writes;++j) {
        for (unsigned f=0;f<2;++f) {
            Board hw=b;
            if (f) hw.lost=j; else hw.dropped=j;
            assert(!run(hw) && !r.sink.width && (!f || hw.writes==j));
            assert(r.dirty || hw.equals(b));
        }
    }
    for (unsigned j=1;j<=ok.n;++j) {
        Board hw=b;
        hw.stale=j;
        assert(!run(hw) && !r.sink.width && (r.dirty || hw.equals(b)));
    }
    for (unsigned i=1;i<=ok.wire.commands;++i) {
        Board hw=b;hw.wire.nackAt=i;
        assert(!run(hw) && !r.sink.width && hw.equals(b) && hw.wire.commands==i);
        if (r.link.sent || hw.wire.linkWrites) assert(r.dirty);
    }
    // A detached peer and a stopped local transmitter are distinct.
    Board unstable=b;
    unstable.wire.channel=AuxWire::Concurrent;
    assert(!run(unstable) && r.dirty && r.link.sourceRestored && !r.link.receiverRestored &&
           unstable.equals(b));
    assert(!rbr::allowed(0x139000) && !rbr::allowed(0x88e8000) &&
           !rbr::allowed(0x88e9000) && !rbr::allowed(0xae90010) && !rbr::allowed(0xae90440) &&
           !rbr::allowed(0xaf08050) && !rbr::allowed(0xaf08188));
}
