// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Wall -Wextra -Werror tests/nx729j_panel_host.cpp
#include <assert.h>
#include <string.h>
#include "../package/NxPanelCore.h"
using namespace nx_panel;

struct Model {
    uint32_t r[128]{}, first=0, second=0, gccValue=1;
    uint32_t rawPower=0x80000000, cfgBefore=0x10000, cfgAfter=0x10000;
    uint32_t blank=0, swaps[16]{};
    unsigned ccFault=0, reads=0, gccReads=0, ccReads=0, changes=0, pushes=0;
    unsigned prepared=0, triggered=0, blankDuringSetup=0, blankAfterTrigger=0, blankOnWait=0;
    unsigned cfgReads=0;
    unsigned level=1023, readCount=0, corruptOn=0;
    unsigned frameWaits=0, releaseAt=0;
    bool noDone=false, busyForever=false, badType=false, gateAfterTrigger=false, powerLossAfterTrigger=false;
    Model() {
        swaps[7]=swaps[11]=1;
        r[regVersion/4]=0x20070000; r[regCtrl/4]=0x1f5; r[regTrig/4]=0x104;
        r[regLanes/4]=0x1f0f;
        r[regClock/4]=0x23f; r[regDma/4]=0x10000000; r[regLength/4]=36;
        r[regIrq/4]=0x02000301; // unrelated masks and frame status, stale CMD
    }
    bool displayOn() const { return desktopActive(&blank,swaps); }
    unsigned blankFrames() const { return swaps[8]; }
    void sleepMs(unsigned) { assert(false); } // no delay for a normal reply
    uint32_t gcc() { ++gccReads; return gccValue; }
    uint32_t cc(unsigned off) {
        ++ccReads;
        if (off==0x9000) return rawPower;
        if (off==0x9004) return (++cfgReads & 1u) ? cfgBefore : cfgAfter;
        if (off==ccFault) return 0;
        return 1;
    }
    uint32_t rd(Reg reg) { ++reads; return r[reg/4]; }
    void wait(unsigned us) {
        if (us!=50) return;
        assert(!changes);
        ++frameWaits;
        if (frameWaits==blankOnWait) blank=1;
        if (frameWaits==releaseAt) {
            r[regStatus/4]=0;
            r[regLanes/4]=0x1f0f;
        }
    }
    void wr(Reg reg, uint32_t v) {
        // A trigger without a completion must not be followed by FIFO reset,
        // retargeting, acknowledgement or another trigger.
        assert(!triggered || (!noDone && !busyForever));
        ++changes;
        switch (reg) {
        case regIrq:
            assert((v&~(done|bta))==0x02000200);
            r[reg/4]&=~(v&(done|bta));
            return;
        case regReset:
            if (v) pushes=0;
            break;
        case regPush:
            assert(r[regTpg/4]==tpgFifo && pushes<2);
            (pushes++ ? second:first)=v;
            return;
        case regGo:
            assert(displayOn());
            ++triggered;
            assert(v==1 && r[regTpg/4]==0x30006 && pushes==2 && r[regDma/4]==0x14000000);
            if (first==0xc0390003) {
                assert(r[regLength/4]==8 && (second&0xff0000ff)==0xff000051);
                level=(second&0xff00)|((second>>16)&255);
                assert(level>=64 && level<=3515);
            } else {
                assert(r[regLength/4]==4 && !second);
                if (first==0xa0060052) {
                    ++readCount;
                    r[regRxCtrl/4]=4u<<16;
                    r[regRx/4]=(badType?0x21000000u:0x22000000u) |
                            ((level+(corruptOn==readCount))<<8) | 0x53;
                    r[regIrq/4]|=bta;
                } else assert(first==0x80370002 || first==0x801500fe);
            }
            if (!noDone) r[regIrq/4]|=done;
            if (busyForever) r[regStatus/4]=2;
            if (gateAfterTrigger) gccValue=0;
            if (powerLossAfterTrigger) cfgBefore=0x8000;
            if (triggered==blankAfterTrigger) blank=1;
            break;
        case regTpg:
            if (v==tpgFifo && ++prepared==blankDuringSetup) blank=1;
            break;
        case regRxCtrl: case regDma: case regLength: break;
        default: assert(false);
        }
        r[reg/4]=v;
    }
    void restored() const {
        assert(!r[regTpg/4] && !r[regReset/4] && r[regDma/4]==0x10000000 &&
               r[regLength/4]==36 && r[regIrq/4]==0x02000300);
    }
};

// Reproduce the boundary between the first DBV reply and second max-return
// request. Both cases have three GO writes, a 4-byte length and a loaded TPG.
struct FrameRace : Model {
    enum Fault { None, Command, Dma, Bta, Unknown, Ulps, Clock, Owner, Length,
                 Trigger, Mask, Completion, ForeignBta };
    bool afterGo, blocked=false;
    unsigned frozenAt=0;
    Fault fault=None;
    explicit FrameRace(bool fired) : afterGo(fired) {
        releaseAt=125; // ~6.25 ms, longer than the 5 ms DMA_DONE poll
    }
    uint32_t rd(Reg reg) {
        if (reg==regRx) assert(!blocked);
        return Model::rd(reg);
    }
    void wr(Reg reg, uint32_t v) {
        assert(!blocked);
        Model::wr(reg,v);
        if (afterGo ? (reg==regGo && triggered==3) :
                      (reg==regLength && prepared==4 && r[regTpg/4]==tpgFifo)) {
            assert(triggered==3 && readCount==1 && r[regLength/4]==4);
            assert(first==(afterGo ? getDbv : maxTwo));
            assert((r[regIrq/4]&(done|bta))==(afterGo ? (done|bta) : 0u));
            frozenAt=changes;
            blocked=true;
            r[regStatus/4]=5;
            r[regLanes/4]=0x1f00;
        }
    }
    void wait(unsigned us) {
        if (!blocked) { Model::wait(us); return; }
        assert(changes==frozenAt);
        if (us!=50) return;
        ++frameWaits;
        if (frameWaits==blankOnWait) blank=1;
        if (frameWaits!=releaseAt) return;
        // Revalidate even when the MDP bit clears on this very sample.
        r[regStatus/4]=0;
        r[regLanes/4]=0x1f1f;
        switch (fault) {
        case None: blocked=false; break;
        case Command: r[regStatus/4]=1; break;
        case Dma: r[regStatus/4]=2; break;
        case Bta: r[regStatus/4]=0x10; break;
        case Unknown: r[regStatus/4]=0x20; break;
        case Ulps: r[regLanes/4]=0x0f0f; break;
        case Clock: gccValue=0; break;
        case Owner: r[regTpg/4]=0; break;
        case Length: r[regLength/4]=8; break;
        case Trigger: r[regTrig/4]^=1; break;
        case Mask: r[regIrq/4]^=2; break;
        case Completion: r[regIrq/4]^=done; break;
        case ForeignBta: r[regIrq/4]|=bta; break;
        }
    }
};

static void frameOverlap() {
    for (unsigned after=0;after<2;++after) {
        FrameRace recovered(after); Session ok;
        assert(!ok.step(recovered,0) && !ok.stopped);
        assert(recovered.frameWaits==125 && recovered.prepared==5 && recovered.triggered==5);
        assert(ok.packets==5 && !ok.writes && recovered.readCount==2);
        assert(ok.base==1023 && ok.current==1023 && ok.response==0x22 && ok.count==4);
        recovered.restored();

        FrameRace blanked(after); Session cancel;
        blanked.blankOnWait=1;
        assert(cancel.step(blanked,0)==EBUSY && !cancel.base && !cancel.writes);
        assert(blanked.triggered==3 && blanked.frameWaits==125);
        blanked.restored();

        // None with no release models a stuck frame. Other cases take
        // ownership away on the first polling interval. Never replay GO.
        const FrameRace::Fault hazards[]={FrameRace::None,FrameRace::Command,FrameRace::Dma,
            FrameRace::Bta,FrameRace::Unknown,FrameRace::Ulps,FrameRace::Clock,FrameRace::Owner,
            FrameRace::Length,FrameRace::Trigger,FrameRace::Mask,FrameRace::Completion,FrameRace::ForeignBta};
        for (auto fault:hazards) {
            if (after && fault==FrameRace::ForeignBta) continue; // BTA belongs to the read
            FrameRace f(after); Session p;
            f.fault=fault;
            f.releaseAt=fault==FrameRace::None ? 0 : 1;
            assert(p.step(f,0)!=0 && p.stopped && !p.writes && !p.base);
            assert(f.frameWaits==(f.releaseAt ? 1u : 340u));
            assert(f.triggered==3 && p.packets==3 && f.changes==f.frozenAt);
            assert(p.step(f,0)==EIO && f.changes==f.frozenAt);
        }
    }
}

// Force a stale count before the second GO or unstable counts while
// draining. The receiving code must not reuse the first good reply.
struct ReplyRace : Model {
    enum Fault { Stale, ExtraAck, ChangedAfterSample, NoReply } fault;
    explicit ReplyRace(Fault f) : fault(f) {}
    void wr(Reg reg, uint32_t v) {
        Model::wr(reg,v);
        if (fault==Stale && prepared==5 && reg==regLength && r[regTpg/4]) {
            assert(first==getDbv && !r[regRxCtrl/4]);
            r[regRxCtrl/4]=4u<<16;
        }
        if (fault==NoReply && reg==regGo && triggered==5)
            r[regRxCtrl/4]=0;
    }
    uint32_t rd(Reg reg) {
        const auto value=Model::rd(reg);
        if (triggered==5 && fault==ExtraAck && reg==regRxCtrl)
            r[regRxCtrl/4]=8u<<16;
        if (triggered==5 && fault==ChangedAfterSample && reg==regRx)
            r[regRxCtrl/4]=8u<<16;
        return value;
    }
};

static void replyGuard() {
    // Linux rm692h0_on writes 0x51 04 00. A VC0 two-byte response with
    // that payload must decode to 1024 independently of the model encoder.
    struct LargeDbv : Model {
        uint32_t rd(Reg reg) {
            if (reg==regRx) return 0x22040000u;
            return Model::rd(reg);
        }
    } known;
    Session capture;
    assert(!capture.step(known,0) && capture.base==1024 && !capture.writes);
    assert(known.readCount==2);
    const ReplyRace::Fault faults[]={ReplyRace::Stale,ReplyRace::ExtraAck,
                                   ReplyRace::ChangedAfterSample,ReplyRace::NoReply};
    for (auto fault:faults) {
        ReplyRace m(fault);
        Session p;
        assert(p.step(m,0)==EIO && p.stopped && !p.base && !p.current && !p.writes);
        assert(p.packets==(fault==ReplyRace::Stale ? 4u : 5u));
        if (fault==ReplyRace::Stale || fault==ReplyRace::NoReply)
            assert(!p.response && !p.count && m.r[regTpg/4]==tpgFifo);
        else m.restored();
        const auto before=m.changes;
        assert(p.step(m,-1)==EIO && m.changes==before);
    }

    struct LostWrite : Model {
        void wr(Reg reg, uint32_t v) {
            Model::wr(reg,v);
            if (reg==regGo && first==longThree) {
                noDone=true;
                r[regIrq/4]&=~done;
            }
        }
    } lost;
    Session s;
    assert(!s.step(lost,0) && !s.writes);
    assert(s.step(lost,-1)==ETIMEDOUT && s.stopped && s.fired);
    assert(s.packets==9 && s.writes==1 && s.current==1023 && lost.level==991);
    assert(s.step(lost,0)==EIO && lost.triggered==9);
}

// Reproduce 0x0800 -> 0x07ff on the phone, including a first, well-formed
// response which still reports 0x0800. Only this case permits a late read.
struct Settling : Model {
    enum Fault { None, WrongFirst, BadFirst, NoFirst, BeforeSleep, Blanked,
                 BlankAndWake, Power, Busy, Owner, Config, Mask, ForeignDone,
                 StaleCount, StillOld, WrongLate, BadLate, NoLate, BlankLate };
    Fault fault=None;
    unsigned previous=0, writeAt=0, writeCount=0, sleeps=0;
    Settling() { level=2048; }
    void sleepMs(unsigned ms) {
        restored();
        assert(ms>=17 && ms<=25 && displayOn() && triggered==writeAt+2);
        assert(writeCount==++sleeps);
        switch (fault) {
        case Blanked: blank=1; break;
        case BlankAndWake: ++swaps[8]; break;
        case Power: cfgBefore=0x8000; break;
        case Busy: r[regStatus/4]=2; break;
        case Owner: r[regTpg/4]=tpgFifo; break;
        case Config: r[regLength/4]^=4; break;
        case Mask: r[regIrq/4]^=0x200; break;
        case ForeignDone: r[regIrq/4]|=done; break;
        case StaleCount: r[regRxCtrl/4]=8u<<16; break;
        default: break;
        }
    }
    void wr(Reg reg, uint32_t v) {
        if (reg==regGo && first==longThree) {
            previous=level;
            writeAt=triggered+1;
            ++writeCount;
            if (previous==2048) assert(second==0xffff0751);
        }
        Model::wr(reg,v);
        if (!writeAt) return;
        if (reg==regIrq && triggered==writeAt+2 && fault==BeforeSleep)
            cfgBefore=0x8000;
        if (reg!=regGo || triggered<=writeAt) return;
        const unsigned at=triggered-writeAt;
        if (at==1 || at==3) { assert(first==maxTwo); return; }
        if (at==2) {
            assert(first==getDbv);
            r[regRx/4]=0x22000053u | (previous<<8);
            if (fault==WrongFirst) r[regRx/4]=0x22000053u; // DBV 0 is real
            if (fault==BadFirst) r[regRx/4]=0x21080053u;
            if (fault==NoFirst) r[regRxCtrl/4]=0;
        } else if (at==4) {
            assert(first==getDbv && sleeps==writeCount);
            if (fault==StillOld) r[regRx/4]=0x22000053u | (previous<<8);
            if (fault==WrongLate) r[regRx/4]=0x22ffff53u;
            if (fault==BadLate) r[regRx/4]=0x2107ff53u;
            if (fault==NoLate) r[regRxCtrl/4]=0;
            if (fault==BlankLate) blank=1;
        }
    }
};

static void delayedVerification() {
    constexpr unsigned na=Session::absent;
    Model fast; Session now;
    fast.level=2048;
    assert(!now.step(fast,0) && now.observed==2048 && now.target==na);
    assert(now.first==na && now.delayed==na && !now.retries);
    assert(!now.step(fast,-1,1) && now.packets==11 && now.writes==1 && !now.retries);
    assert(now.first==2047 && now.observed==2047 && now.target==2047 && now.delayed==na);
    fast.restored();

    Settling m; Session s;
    assert(!s.step(m,0) && s.base==2048 && s.current==2048 && !m.sleeps);
    assert(!s.step(m,-1,1) && s.packets==13 && s.writes==1 && s.retries==1);
    assert(s.first==2048 && s.observed==2047 && s.target==2047 && s.delayed==2047);
    assert(s.current==2047 && !s.stopped && m.writeCount==1 && m.sleeps==1);
    assert(!strcmp(s.phase,"idle") && s.command==getDbv && s.response==0x22 && s.count==4);
    m.restored();
    assert(!s.step(m,0) && s.packets==21 && s.writes==2 && s.retries==2);
    assert(s.first==2047 && s.observed==2048 && s.target==2048 && s.delayed==2048);
    assert(s.current==2048 && !s.stopped && m.writeCount==2 && m.sleeps==2);
    m.restored();

    for (int i=Settling::WrongFirst;i<=Settling::BlankLate;++i) {
        Settling f; Session p;
        f.fault=Settling::Fault(i);
        assert(!p.step(f,0));
        assert(p.step(f,-1,1)!=0 && p.stopped && p.current==2048 && p.target==2047);
        assert(p.writes==1 && f.writeCount==1);
        const bool slept=i>=Settling::Blanked;
        const bool retried=i>=Settling::StillOld;
        assert(f.sleeps==unsigned(slept) && p.retries==unsigned(retried));
        assert(p.packets==(retried ? 13u:11u) && p.packets==f.triggered);
        if (i==Settling::WrongFirst) assert(p.first==0 && p.observed==0);
        else if (i==Settling::BadFirst || i==Settling::NoFirst)
            assert(p.first==na && p.observed==na);
        else assert(p.first==2048);
        if (i==Settling::StillOld) assert(p.delayed==2048 && p.observed==2048);
        else if (i==Settling::WrongLate) assert(p.delayed==65535 && p.observed==65535);
        else assert(p.delayed==na);
        if (i==Settling::BadLate || i==Settling::NoLate || i==Settling::BlankLate)
            assert(p.observed==na);
        const unsigned changes=f.changes;
        assert(p.step(f,0)==EIO && changes==f.changes && p.target==2047);
    }
}

static void displayGuard() {
    Model dark; Session s; Sample state;
    assert(!desktopActive(nullptr,dark.swaps) && !desktopActive(&dark.blank,nullptr));
    uint32_t *signals[]={&dark.blank,&dark.swaps[7],&dark.swaps[11]};
    for (auto *flag:signals) {
        *flag ^= 1;
        assert(!sample(dark,state) && state.gate==Gate::Display);
        assert(s.step(dark,0)==EBUSY && !s.stopped);
        assert(!dark.gccReads && !dark.ccReads && !dark.reads && !dark.changes);
        *flag ^= 1;
    }
    assert(!s.step(dark,0) && s.base==1023);
    dark.blank=1;
    unsigned before=dark.changes;
    assert(s.step(dark,-1)==EBUSY && s.step(dark,0)==EBUSY && s.step(dark,1)==EBUSY);
    assert(dark.changes==before && !s.writes && !s.stopped);

    Model wait; Session queued;
    wait.r[regStatus/4]=4;
    wait.blankOnWait=1;
    assert(queued.step(wait,0)==EBUSY && wait.frameWaits==1 && !wait.changes);

    // Blanking during preparation must unwind the FIFO without GO.
    // A completed read racing a blank must not establish a baseline.
    for (unsigned at=1;at<=5;++at) {
        Model setup; Session p;
        setup.blankDuringSetup=at;
        assert(p.step(setup,0)==EBUSY && !p.base && !p.writes && setup.triggered==at-1);
        setup.restored();
        Model fired; Session q;
        fired.blankAfterTrigger=at;
        assert(q.step(fired,0)==EBUSY && !q.base && !q.writes && fired.triggered==at);
        fired.restored();
    }
    // Five baseline packets, then page, max and read. Blank just before
    // the write or during the write/readback. Never claim an unverified DBV.
    Model veto; Session v;
    assert(!v.step(veto,0));
    veto.blankDuringSetup=9;
    assert(v.step(veto,-1)==EBUSY && !v.writes && veto.triggered==8 && veto.level==1023);
    veto.restored();
    for (unsigned at=9;at<=11;++at) {
        Model raced; Session p;
        assert(!p.step(raced,0));
        raced.blankAfterTrigger=at;
        assert(p.step(raced,-1)==EBUSY && p.stopped && p.writes==1 && p.current==1023);
        assert(raced.level==991 && raced.triggered==at);
        raced.restored();
        raced.blank=0;
        assert(p.step(raced,0)==EIO && raced.triggered==at);
    }
    struct BriefBlank : Model {
        unsigned at=0;
        bool interrupted=false;
        bool displayOn() {
            if (triggered==at && !interrupted) { interrupted=true; return false; }
            return Model::displayOn();
        }
    };
    for (unsigned at=1;at<=11;++at) {
        BriefBlank m;
        m.at=at;
        Session p;
        if (at>5) assert(!p.step(m,0));
        assert(p.step(m,at>5 ? -1 : 0)==EBUSY && m.interrupted && m.displayOn());
        assert(m.triggered==at && p.packets==at && p.stopped==(at>=9));
        assert(p.base==(at>5 ? 1023u : 0u) && p.current==p.base);
        assert(p.writes==(at>=9 ? 1u : 0u));
        m.restored();
    }
}

// Insert a frame edge at the initial admission sample or at the final
// STATUS/lane check, before the FIFO for a selected packet has been loaded.
struct Admission : Model {
    unsigned after=7, sampleAt=2, samples=0, edgeStatus=0, edgeLanes=0x1f00;
    bool wake=false, edgeRead=false;
    Reg change=regVersion;
    uint32_t mask=0;
    Admission() { level=2048; }
    uint32_t rd(Reg reg) {
        if (triggered==after && !r[regTpg/4]) {
            if (reg==regVersion && samples==sampleAt) {
                r[change/4]^=mask;
                if (wake) ++swaps[8];
            }
            // sample() reads lanes first. The immediate check reads STATUS first.
            if (reg==regLanes && !edgeRead && (sampleAt==1 ? samples==0 : samples==2)) {
                edgeRead=true;
                return edgeLanes;
            }
            if (reg==regStatus && ++samples==sampleAt) return edgeStatus;
        }
        return Model::rd(reg);
    }
};

static void admissionRace() {
    for (unsigned sampleAt=1;sampleAt<=2;++sampleAt) {
        for (unsigned at=5;at<=10;++at) {
            Admission m; Session s;
            m.sampleAt=sampleAt; m.after=at;
            assert(!s.step(m,0));
            const int result=s.slider(m,1900,0);
            assert(!s.fired && !strcmp(s.phase,"admit") && s.packets==at);
            assert(s.admissionLanes==0x1f00 && m.r[regLanes/4]==0x1f0f);
            m.restored();
            if (at<9) {
                assert(result==EAGAIN && !s.stopped && !s.writes && s.current==2048);
                if (at==7) assert(s.command==getDbv && !s.status && s.target==Session::absent);
                assert(!s.slider(m,1900,0) && s.current==1920 && s.writes==1 && s.packets==at+6);
                m.restored();
            } else {
                assert(result==EBUSY && s.stopped && s.writes==1 && s.current==2048 && m.level==1920);
                assert(s.slider(m,1900,0)==EIO && s.packets==at && s.writes==1);
            }
        }
    }
    for (unsigned status=4;status<=5;++status) {
        Admission m; Session s;
        m.edgeStatus=status;
        assert(!s.step(m,0));
        assert(s.slider(m,1735,0)==EAGAIN && !s.writes && !s.stopped);
        ++m.level; // always compare a new DBV before the deferred write
        assert(s.slider(m,1735,0)==EIO && s.stopped && !s.writes);
    }
    struct Hazard { Reg reg; unsigned mask; };
    const Hazard hazards[]={{regTpg,1},{regDma,1},{regLength,4},{regIrq,done},{regIrq,bta},
                            {regRxCtrl,4u<<16},{regIrq,2},{regTrig,16},{regAck,1},
                            {regStatus,2},{regLanes,0x10000},{regClock,1}};
    for (auto fault:hazards) {
        Admission m; Session s;
        assert(!s.step(m,0));
        m.change=fault.reg; m.mask=fault.mask;
        assert(s.slider(m,1735,0)==EBUSY && !s.writes && s.packets==7);
    }
    const unsigned unsafe[]={1,2,7,0x10,0x80000000};
    for (unsigned status:unsafe) {
        Admission m; Session s;
        m.edgeStatus=status;
        assert(!s.step(m,0));
        assert(s.slider(m,1735,0)==EBUSY && !s.writes && s.packets==7);
    }
    Admission wake; Session s;
    wake.wake=true;
    assert(!s.step(wake,0));
    assert(s.slider(wake,1735,0)==EBUSY && !s.writes && wake.swaps[8]==1);
    Admission manual; Session test;
    assert(!test.step(manual,0));
    assert(test.step(manual,-1)==EBUSY && !test.writes);
}

static void nativeSlider() {
    using namespace nx_slider;
    assert(!level(0) && !level(last+1) && level(1)==low && level(last)==high);
    for (unsigned x=low;x<=high;++x) assert(level(scale(x))==x);
    for (unsigned x=first+1;x<=last;++x) assert(level(x)>=level(x-1));
    Mailbox box;
    box.submit(first,7);
    box.submit(last,7);
    assert(box.drain().goal(7)==high && !box.drain().goal(7));
    box.submit(first,7);
    assert(!box.drain().goal(8)); // blank between the request and service
    box.submit(first,8);
    assert(box.drain().goal(8)==low);
    box.submit(last,8); // later request during a DSI transfer
    assert(!box.resume(low,8) && box.drain().goal(8)==high);
    box.submit(0,8);
    assert(!box.resume(high,8) && !box.drain().goal(8));
    assert(box.resume(high,8) && box.drain().goal(8)==high);
    assert(!box.resume(high,8,4) && !box.pending());
    assert(box.resume(high,UINT32_MAX,3));
    const auto pending=box.drain();
    assert(pending.goal(UINT32_MAX)==high && !pending.goal(0) && pending.retries==3);
    Model m; Session p;
    m.level=high;
    assert(p.slider(m,low,0)==ERANGE && !m.changes);
    assert(!p.step(m,0) && p.current==high && !p.writes);
    assert(p.slider(m,0,0)==ERANGE && p.slider(m,high+1,0)==ERANGE);
    assert(!p.slider(m,high,0) && p.packets==5);
    assert(p.slider(m,low,1)==EBUSY && !p.writes);
    const unsigned ends[]={low,high};
    for (unsigned goal : ends) {
        for (unsigned i=0;i<8;++i) {
            const auto before=p.current;
            assert(!p.slider(m,goal,0) && p.current==m.level && p.current==next(before,goal));
            m.restored();
        }
        assert(p.current==goal);
    }
    assert(p.writes==16 && !p.stopped);
    ++m.swaps[8];
    assert(p.slider(m,low,0)==EBUSY && p.writes==16);
    assert(!p.slider(m,1701,1) && p.current==1920);
    assert(!p.slider(m,1701,1) && p.current==1792);
    assert(!p.slider(m,1701,1) && p.current==1701);
    m.level=1700;
    assert(p.slider(m,low,1)==EIO && p.stopped && p.writes==19);
    assert(p.slider(m,high,1)==EIO && p.writes==19);
    Settling slow; Session q;
    assert(!q.step(slow,0));
    assert(!q.slider(slow,2047,0) && q.retries==1 && q.writes==1);
    Model other; Session unknown;
    assert(!unknown.step(other,0) && unknown.slider(other,low,0)==ERANGE && !unknown.writes);
}

int main() {
    admissionRace();
    nativeSlider();
    displayGuard();
    replyGuard();
    frameOverlap();
    delayedVerification();
    static_assert(dbvWord(1023)==0xffff0351 && dbvWord(1024)==0xff000451);
    Model m;
    Session s;
    Sample snap;
    assert(sample(m,snap) && !m.changes && snap.gate==Gate::Ready);
    assert(s.step(m,2)==EINVAL && !m.changes);
    assert(s.step(m,1,0)==EINVAL && s.step(m,-1,33)==EINVAL && s.step(m,0,1)==EINVAL && !m.changes);
    assert(s.step(m,-1,1)==EAGAIN && !m.changes);
    assert(s.step(m,1)==EAGAIN && s.step(m,-1)==EAGAIN && !m.changes);
    assert(!s.step(m,0) && s.base==1023 && s.current==1023 && s.writes==0);
    for (int i=0;i<4;++i) assert(!s.step(m,-1));
    assert(s.step(m,-1)==ERANGE && m.level==895 && s.writes==4);
    assert(!s.step(m,0) && m.level==1023);
    assert(!s.step(m,1) && m.level==1055);
    assert(!s.step(m,0) && m.level==1023);
    m.restored();
    for (unsigned amount=1;amount<=32;++amount) {
        Model variable;
        Session v;
        assert(!v.step(variable,0));
        assert(!v.step(variable,-1,amount) && v.current==1023u-amount && v.writes==1);
        assert(!v.step(variable,1,amount) && v.current==1023 && v.writes==2);
        variable.restored();
    }
    // Raw bit 31 is not the MDSS power acknowledgement. Both CFG samples
    // must report UP complete, even if the raw register still says ON.
    Model cfgOnly;
    cfgOnly.rawPower=0x802;
    cfgOnly.cfgBefore=0x10007; cfgOnly.cfgAfter=0x10008;
    assert(sample(cfgOnly,snap) && snap.gate==Gate::Ready && cfgOnly.cfgReads==2);
    assert(snap.power==0x802 && snap.cfg==0x10007 && snap.cfg2==0x10008 && !cfgOnly.changes);
    Model invalidRaw; invalidRaw.rawPower=UINT32_MAX;
    assert(!sample(invalidRaw,snap) && snap.gate==Gate::Power && snap.power==UINT32_MAX);
    assert(!invalidRaw.cfgReads && !invalidRaw.reads && !invalidRaw.changes);
    const uint32_t powerFaults[]={0,0x8000,0x18000,0x80000000,UINT32_MAX};
    for (auto value:powerFaults) {
        for (unsigned after=0;after<2;++after) {
            Model f; Session p;
            f.gccValue=0x80000003;
            (after ? f.cfgAfter : f.cfgBefore)=value;
            Sample state;
            assert(!sample(f,state) && state.gate==Gate::Power && state.power==0x80000000);
            assert((after ? state.cfg2 : state.cfg)==value && f.ccReads==(after ? 9u : 2u));
            f.cfgReads=0;
            assert(p.step(f,0)==ENOTSUP && !f.reads && !f.changes && !p.packets);
        }
    }
    Model lostPower; Session inFlight;
    lostPower.powerLossAfterTrigger=true;
    assert(inFlight.step(lostPower,0)==EIO && inFlight.stopped && inFlight.packets==1 && !inFlight.writes);
    assert(lostPower.r[regTpg/4]==tpgFifo); // no reset after power loss
    const unsigned gates[]={0x80a4,0x800c,0x8004,0x8028,0x802c,0x8038};
    for (auto g:gates) {
        Model f; Session p;
        f.ccFault=g;
        assert(p.step(f,0)==ENOTSUP && !f.reads && !f.changes);
    }
    const uint32_t disabled[]={0,2,0x80000000,0x80000001,0x80000002,UINT32_MAX};
    for (auto value:disabled) {
        Model off; off.gccValue=value;
        assert(!sample(off,snap) && snap.gate==Gate::Gcc && !off.ccReads && !off.reads && !off.changes);
    }
    const uint32_t enabled[]={3,0x80000003,0x88000003};
    for (auto value:enabled) {
        Model hw; hw.gccValue=value;
        assert(sample(hw,snap) && snap.gate==Gate::Ready && hw.ccReads && hw.reads && !hw.changes);
        for (auto g:gates) {
            Model f; Session p;
            f.gccValue=value; f.ccFault=g;
            assert(p.step(f,0)==ENOTSUP && !f.reads && !f.changes);
        }
        Session lost; hw.gateAfterTrigger=true;
        assert(lost.step(hw,0)==EIO && lost.stopped && !lost.writes);
    }
    // Other DISPCC branches do not share the GCC hardware gating rule.
    assert(!running(0x80000003));
    for (unsigned status=4;status<=5;++status) {
        Model frame; Session bounded;
        frame.gccValue=0x80000003;
        frame.r[regStatus/4]=status; frame.r[regLanes/4]=0x1f00;
        assert(bounded.step(frame,0)==EBUSY && frame.frameWaits==340 && !frame.changes && !bounded.stopped);
        frame.releaseAt=345;
        assert(!bounded.step(frame,0) && frame.frameWaits==345 && bounded.base==1023 && !bounded.writes);
        Model ulps;
        ulps.r[regStatus/4]=status; ulps.r[regLanes/4]=0xf00;
        assert(!acquireIdle(ulps,snap) && !ulps.frameWaits && !ulps.changes);
    }
    const uint32_t notFrame[]={1,2,6,7,8,0x10,0x15,0x80000004};
    for (auto busy:notFrame) {
        Model f;
        f.r[regStatus/4]=busy;
        assert(!acquireIdle(f,snap) && !f.frameWaits && !f.changes);
    }
    struct Fault { Reg reg; uint32_t value; };
    const Fault bad[]={{regVersion,0},{regCtrl,0x1f7},{regTrig,0},{regDma,0x80000000},
        {regTpg,1},{regIrq,2},{regIrq,error},{regStatus,4},{regFifo,0x400},{regPhy,1},
        {regPll,0x10000},{regClock,0},{regTimeout,1},{regAck,1},{regRxCtrl,1},{regReset,1},
        {regLanes,0x11f0f},{regLanes,0x1f0e},{regFifo,0x4000},{regStatus,0x80000000},{regCtrl,0xf5}};
    for (auto fault:bad) {
        Model f; Session p;
        f.r[fault.reg/4]=fault.value;
        assert(p.step(f,0)!=0 && !f.changes);
    }
    for (unsigned kind=0;kind<7;++kind) {
        Model f; Session p;
        f.noDone=kind==0; f.busyForever=kind==1; f.badType=kind==2;
        f.corruptOn=kind==3 ? 2 : kind==4 ? 4 : 0;
        f.gateAfterTrigger=kind==5;
        if (kind==6) f.level=3516;
        if (kind==4) assert(!p.step(f,0));
        assert(p.step(f,kind==4 ? 1:0)!=0 && p.stopped && p.writes==(kind==4 ? 1u:0u));
        unsigned before=f.changes;
        assert(p.step(f,0)==EIO && f.changes==before);
        if (kind==0 || kind==1 || kind==5)
            assert(f.r[regTpg/4]==tpgFifo && f.triggered==1 && f.r[regLength/4]==4);
        else f.restored();
    }
    Model bright; Session cap; bright.level=2047;
    assert(!cap.step(bright,0));
    assert(cap.step(bright,1)==ERANGE && !cap.writes);
    Model dim; Session floor; dim.level=64;
    assert(!floor.step(dim,0));
    assert(floor.step(dim,-1)==ERANGE && !floor.writes);
    Model drift; Session owned;
    assert(!owned.step(drift,0)); ++drift.level;
    assert(owned.step(drift,1)==EIO && !owned.writes && owned.stopped);
}
