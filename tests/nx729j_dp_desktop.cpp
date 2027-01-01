// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_dpu_board.h"
#include "NxDpPresenter.h"
namespace simulation {
using namespace model;
static nx_dpu::Storage pool{};
static nx_dp_aux::Scratch tmp{};
static nx_dp_aux::TxBank txBank{};
static nx_dp_aux::VideoBank chartBank{};
using DpuReport=nx_dpu::Report;
using namespace nx_desk;
enum Trouble { Good, OwnerLost, Identity, Hung, NoLatch, Overrun, Gone, Transport,
               HighTemp, Cancel, Expire, SinkChanged, NoHeartbeat, NoPublish, LostWrite,
               LostProof, Disconnect, NoClock, WrongWidth, Misc };
struct Desktop : Screen {
    Portal queue{};
    DpuReport result{};
    nx_dp_aux::Report aux{};
    Exit why=None;
    Trouble problem=Good;
    unsigned signals=0, pending=0, previous=0, start=0, duration=3600;
    unsigned lastProof=0,changes=0;
    unsigned irq=0,waits=0,paused=0,serialNow=4,irqProof=0;
    bool reversed=false;
    Desktop(bool rev,bool two) : Screen(rev,true,two),reversed(rev) {
        desktop=true;
        reg(intf+0xac)=0xffffff80;
    }
    uint64_t nowMs() {return 1000+since/1000;}
    int desktopEvent(unsigned &serial) {
        serial=serialNow;
        if (!irq || changes<5 || irqProof) return 1;
        if (!waits) { paused=swaps;serial=++serialNow; }
        assert(swaps==paused && lastProof && wire.serviceReads==1);
        ++waits;
        if (irq==3) return 0;
        if (irq==4) serial=0;
        if (irq==5 || (irq!=1 && waits<=4)) return 2;
        if (irq==6) return 1;
        if (irq==7) wire.serviceAt=2;
        if (irq==8) wire.channel=AuxWire::ChangedPeer;
        if (irq==10) wire.serviceAt=3;
        return 3;
    }
    bool desktopCheck(unsigned serial) {
        assert(serial==serialNow);
        if (irq && serial==5 && !irqProof) {
            assert(wire.serviceReads==3 && swaps==paused && since-lastProof<250000);
            if (irq==9) return false; // raced a new event while reading DPCD
            irqProof=serial;
        }
        if (lastProof) {
            assert((irq || since-lastProof>=1000000) && since-lastProof<1200000);
            if (problem==LostProof) return false;
        }
        lastProof=since;
        return true;
    }
    int desktopLease() {
        if (!start) return 1;
        if (problem==Expire && since-start>=120000) return 0;
        if (problem==Cancel || (since-start>=duration*1000 && !pending)) return 2;
        return 1;
    }
    bool desktopSignal() {
        ++signals;
        if (queue.halted()) {
            assert(queue.state()==Pinned || (!mem && !mapped && !fetching));
            assert(queue.mayUnmap()==(queue.state()==Disconnected));
            queue.leave();
            return true;
        }
        assert(queue.visible() && !queue.mayUnmap());
        ShengDpTiming m{};
        assert(queue.mode(&m) && m.preferred);
        const unsigned w=wire.small() ? 1280 : 1920,h=wire.small() ? 720 : 1080;
        assert(m.h_active==w && m.v_active==h);
        if (queue.state()==Publishing) {
            if (problem==Hung && start) return true;
            assert(!start && !queue.beats() && mapped && fetching && running && !swaps);
            start=since;
            if (problem==NoPublish) return false;
            if (problem==Hung) return true;
            uint8_t edid[512]{};
            assert(!queue.edid(edid,64) && queue.edid(edid,sizeof edid)==256 && !memcmp(edid,tmp.raw,256));
            assert(!queue.offer(4,w*4,w,h,mem));
            auto bad=m;
            bad.h_active=42;
            assert(!queue.join(bad));
            if (problem==WrongWidth) {queue.reject();return true;}
            assert(queue.join(m) && !queue.join(m));
            assert(!queue.offer(3,w*4,w,h,mem) && !queue.offer(8,w*4,w,h,mem));
            assert(!queue.offer(4,w*4+64,w,h,w*h*4) && !queue.offer(7,w*4+64,w,h,2*mem));
            assert(!queue.offer(5,w*4-1,w,h,mem) && !queue.offer(5,UINT32_MAX,w,h,mem));
            assert(!queue.offer(5,w*4,w-2,h,mem) && !queue.offer(4,w*4,w,h,UINT64_MAX));
            assert(!queue.retire(1) && !queue.latched(0));
            if (problem==NoLatch) stuckSwap=true;
            if (problem==LostWrite) droppedAt=stores+1;
        }
        if (problem!=NoHeartbeat) queue.heartbeat();
        if (pending) {
            if (!queue.latched(pending)) return true;
            assert(swaps==pending && reg(intf+0xac)!=previous && !reg(ctl+0x18));
            assert(!queue.retire(pending));
            pending=0;
            ++changes;
        }
        if (since-start>=duration*1000 || problem==Cancel) return true;
        if (changes==3) {
            if (problem==OwnerLost) reg(0x180fc)=16;
            if (problem==Identity) provider=0xdead0002;
            if (problem==Overrun) reg(mdp+0x14)=underflow;
            if (problem==Gone) cable=false;
            if (problem==Transport) videoFault=6;
            if (problem==HighTemp) stale=n+1;
            if (problem==SinkChanged) wire.channel=AuxWire::ChangedPeer;
            if (problem==Disconnect) wire.serviceAt=2;
            if (problem==NoClock) power=false;
            if (problem==Misc) queue.reject();
        }
        const unsigned slot=4+(changes%4);
        const unsigned row=w*4+(slot==5 ? 256 : 0);
        previous=reg(intf+0xac);
        pending=queue.offer(slot,row,w,h,uint64_t(row)*h);
        if (problem==Misc && changes==3) return true;
        assert(pending==changes+1 && !queue.latched(pending) && !queue.offer(4,row,w,h,row*h));
        return true;
    }
    bool play() {
        using Dpu=nx_dpu::Plane<Desktop>;
        auto request=target(reversed);
        request.lanes=wire.assigned;
        DpuReport audit{};
        assert(Dpu(*this,pool,audit).inspect() && Probe<Desktop>(*this,aux).run(request,3,true,{},tmp));
        const auto prior=aux.before;
        Dpu d(*this,pool,result,true);
        assert(d.inspect(&audit.info));
        auto output=d.feed();
        Presenter<Desktop> present(*this,d,queue,tmp,10,wire.assigned,why);
        auto stream=present.stream();
        assert(!Probe<Desktop>(*this,aux).run(request,4,false,prior,tmp,&txBank,&chartBank,0,nullptr,nullptr,&stream));
        const bool ok=Probe<Desktop>(*this,aux).run(request,4,false,prior,tmp,&txBank,&chartBank,0,nullptr,&output,&stream);
        const bool retired=present.close(result);
        assert(queue.halted() && !queue.visible() && !queue.edid(tmp.raw,sizeof tmp.raw));
        assert(!queue.offer(4,7680,1920,1080,8388608));
        return ok && retired;
    }
};
}
int main() {
    using namespace simulation;
    for (unsigned i=0;i<6;++i) {
        Desktop hw(i&1,i>=2);
        if (i>=4) hw.wire.hbr(i&1?20:10);
        if (!i) hw.duration=45000;
        auto before=hw;
        assert(hw.play() && hw.restored(before) && !hw.aux.dirty);
        auto v=hw.queue.view();
        assert(v.khz==(i>=4?270000:162000) && v.lanes==(i>=2?2:4) && v.width==(i&2?1280:1920));
        assert(v.state==Disconnected && v.detached && v.offers==v.shown && v.shown==hw.changes);
        assert(v.frames>=hw.duration/18 && v.checks>=hw.duration/1100 && hw.why==Stopped &&
               hw.changes>=hw.duration/22 && v.blanks>=hw.duration/100 && v.client>160);
        assert(!hw.mem && !hw.mapped && !hw.fetching && hw.release==1 && hw.unmaps==1);
    }
    for (unsigned i=1;i<=10;++i) for (unsigned lane=0;lane<3;++lane) {
        Desktop hw(i&1,lane);
        if (lane==2) hw.wire.hbr();
        hw.irq=i;
        auto before=hw;
        assert(hw.play()==(i<=2));
        assert(!hw.mapped && !hw.fetching && !hw.mem && hw.unmaps==1 && hw.release==1);
        if (i<=2) {
            assert(hw.irqProof==5 && hw.why==Stopped && hw.restored(before));
            assert(hw.waits==(i==1?1u:5u) && hw.changes>=150 && hw.wire.serviceReads>=5);
        } else {
            assert(!hw.irqProof && hw.swaps==hw.paused && hw.waits<=11 && hw.why!=Stopped);
            if (i==5) assert(hw.waits==11 && hw.wire.serviceReads==1);
        }
    }
    for (unsigned i=1;i<=Misc;++i) {
        Desktop hw(true,true);
        hw.problem=Trouble(i);
        const bool clean=hw.play();
        assert(clean==(i==Cancel));
        if (i==OwnerLost || i==Identity || i==NoLatch || i==NoClock) {
            assert(hw.result.retained && hw.queue.state()==Pinned && hw.mapped && hw.mem && !hw.release);
        } else {
            assert(hw.result.released && hw.queue.state()==Disconnected && !hw.mapped && !hw.mem);
        }
        if (i==NoLatch) assert(!hw.queue.view().shown && hw.why==Latch);
        if (i==LostProof) assert(hw.why==nx_desk::Sink);
        if (i==Hung || i==NoHeartbeat || i==Misc) assert(hw.why==Client);
    }
}
