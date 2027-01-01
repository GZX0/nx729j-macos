// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "../package/NxUcsi.h"

using nx_ucsi::Query;
using nx_ucsi::View;
namespace {
constexpr uint32_t complete=1u<<31, ack=1u<<29;
struct Fixture {
    Query q{};
    uint64_t now=10;
    uint8_t data[64]={0x0b,0x80,0,0,1,0,0,0,0x11};
    unsigned sent=0;
    explicit Fixture(unsigned version=0x110, bool configure=false) {
        data[12]=uint8_t(version);
        data[13]=uint8_t(version>>8);
        data[14]=0xff; // reserved bytes are not part of the version
        assert(q.start(now,configure) && !q.start(now));
    }
    void tick(unsigned expected,int rc=0) {
        q.tick(now,[&](const uint8_t *p,unsigned n) {
            assert(expected);
            uint8_t want[64]={0x0b,0x80,0,0,1};
            want[8]=expected==1 ? 0x11 : 0x12;
            if (expected==4) {
                want[20]=5; want[22]=1; want[23]=0x80;
            } else if (expected!=1) {
                want[20]=expected==2 ? 0x12 : 4;
                want[22]=expected==2 ? 1 : expected==5 ? 3 : 2;
            }
            assert(n==(expected==1 ? 12u : 64u) && !memcmp(want,p,n));
            if (!rc) ++sent;
            expected=0;
            return rc;
        });
        assert(!expected);
    }
    void read(uint32_t cci,unsigned bytes=64) {
        for(unsigned i=0;i<4;++i) data[16+i]=uint8_t(cci>>(8*i));
        data[31]=0x40;
        assert(q.receive(data,bytes,now));
    }
    void done() {
        const uint8_t p[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
        assert(q.receive(p,sizeof p,now));
    }
    Query::Notice notify(uint32_t cci=0, uint32_t cc=0, unsigned bytes=24, uint8_t type=2) {
        uint8_t p[24]={0x0b,0x80,0,0,type,0,0,0,0x13};
        for (unsigned i=0;i<4;++i) {
            p[12+i]=uint8_t(cci>>(8*i));
            p[16+i]=uint8_t(cc>>(8*i));
        }
        Query::Notice notice{};
        assert(q.receive(p,bytes,now,&notice));
        return notice;
    }
    void get() {
        tick(1); tick(0); read(0); tick(2); done();
        tick(0); now+=20; tick(1);
    }
    void verify() {
        tick(3); notify(); done(); notify(); now+=20; tick(1);
    }
    uint64_t registeredGet(uint32_t status) {
        data[30]=0x2b;
        get(); read(status); verify(); read(ack);
        // Start at the registered-session boundary. The GLINK integration
        // test covers the preceding capability and registration commands.
        q.view.events.basic=q.view.events.enabled=true;
        q.view.events.connectors=1;
        const auto start=now;
        assert(q.start(start));
        get();
        return start;
    }
    void failed(Query::Error error) {
        assert(q.view.phase==View::Failed && q.view.error==error && !q.view.status);
        assert(!q.view.contract.generation && !q.view.contract.rdo && !q.view.contract.bc);
        assert(!q.start(now+10));
        tick(0);
    }
};

void retireDpEdge() {
    for (unsigned edge=0;edge<=10;++edge) for (unsigned fault=0;fault<8;++fault) {
        Fixture f;
        f.data[30]=0x6b;
        f.get(); f.read(complete|0x900); f.verify(); f.read(ack);
        auto &v=f.q.view;
        v.events.basic=v.events.enabled=true;
        v.events.connectors=1; v.events.capGen=1;
        v.events.indications=v.events.confirmed=2; v.events.lastGen=1;
        v.events.lastStatus=0x406b0a44;
        if (fault==1) ++v.events.indications;
        if (fault==2) v.events.lastStatus=0x202b0000;
        if (fault==3) v.events.capGen=0;
        assert(f.q.start(++f.now));
        const auto begin=f.sent;
        unsigned at=0;
        auto event=[&](){
            if (at++!=edge) return;
            f.q.cableChanged(fault==4?UINT32_MAX:42u);
            if (fault==5) f.q.cableChanged(43);
            if (fault==6) f.q.cableChanged();
            assert(!v.drainedPan || !f.q.running());
        };
        event();
        if (f.q.running()) {f.tick(1); event(); f.read(ack); event();}
        if (f.q.running()) {
            f.tick(2); event(); f.done(); event(); f.now+=20;
            f.tick(1); event();
            if (fault==7) f.data[30]=0x2b;
            f.read(complete|0x900); event();
            f.tick(3); event(); f.done(); event(); f.now+=20;
            f.tick(1); event(); f.read(ack); event();
        }
        const bool valid=edge<10 && (!fault || (fault==7 && edge<3));
        assert(v.drained(42)==valid && bool(v.drainedPan)==valid);
        assert(!v.drained(0) && !v.drained(43) && !v.drained(UINT32_MAX));
        assert(v.phase==View::Expired && !v.status && !v.fresh(f.now) &&
               !v.contract.generation && !v.contract.rdo);
        assert(f.sent-begin==(edge==0?0u:edge<=2?1u:5u));
        if (valid) {
            auto bad=v; bad.trace.cci|=2; assert(!bad.drained(42));
            bad=v; bad.status=0x406b0000; assert(!bad.drained(42));
            bad=v; bad.trace.ackRx^=1; assert(!bad.drained(42));
            bad=v; bad.contract.generation=v.generation; assert(!bad.drained(42));
            bad=v; bad.phase=View::Ready; assert(!bad.drained(42));
            assert(f.q.start(++f.now) && !v.drainedPan && !v.status);
        }
    }
}

void rawStatus() {
    for (unsigned v=0x110;v<=0x120;v+=0x10) for (unsigned bc=0;bc<4;++bc) {
        Fixture f(v);
        const auto &record=f.q.view.contract;
        const unsigned size=v==0x110 ? 9 : 11;
        f.get();
        f.data[30]=0x6b;
        f.data[32]=0x78; f.data[33]=0x56; f.data[34]=0x34; f.data[35]=0x92;
        f.data[36]=uint8_t(0xfc|bc); // other bits include 1.2 PD version
        f.data[37]=0xfe; f.data[38]=0xf1;
        f.read(complete|(size<<8));
        assert(!record.generation && !record.rdo && !record.bc);
        f.verify();
        assert(!record.generation && !record.rdo && !record.bc);
        memset(f.data+32,0,7); // the ACK buffer carries no status payload
        f.read(ack);
        assert(f.sent==5 && f.q.view.fresh(f.now) && record.generation==1 &&
               record.rdo==0x92345678 && record.bc==bc);
        if (bc==1) f.q.stop(Query::Link);
        else if (bc==2) f.q.cableChanged();
        else if (bc==3) assert(f.q.start(f.now));
        else f.notify();
        assert(!record.generation && !record.rdo && !record.bc);
    }
}

void firstNotifications() {
    using Notice=Query::Notice;
    for (unsigned version=0x110;version<=0x120;version+=0x10) {
        const unsigned bytes=version==0x110 ? 9 : 11;
        Fixture f(version,true);
        f.tick(1); f.read(0); f.tick(4,-1);
        f.now+=50; f.tick(4);
        assert(f.notify(complete,2)==Notice::Command);
        f.done(); f.now+=20; f.tick(1); f.read(1u<<28);
        f.now+=50; f.tick(1); f.read(complete);
        assert(!f.q.view.status && !f.q.view.sampled);
        f.tick(3); f.done(); assert(f.notify(ack,2)==Notice::Command);
        f.now+=20; f.tick(1); f.read(complete);
        f.now+=50; f.tick(1); f.read(ack);
        assert(f.q.running() && !f.q.view.sampled && !f.q.view.status);
        assert(!f.q.view.trace.getRx && !f.q.view.trace.ackRx);
        f.tick(2); f.done(); f.now+=20; f.tick(1); f.read(ack);
        f.now+=50; f.tick(1); f.read(complete|(bytes<<8));
        f.verify(); f.read(ack);
        assert(f.sent==12 && f.q.view.fresh(f.now) && f.q.view.generation==1);
        assert(f.q.view.status==0x40000000 && f.q.view.trace.reads==8);
        assert(!f.q.start(f.now,true) && f.q.start(f.now));
        f.tick(1); f.read(ack); f.tick(2);
    }
    // SET expects a zero-byte completion. A response to a stale GET,
    // even one matching this version's exact length, cannot complete it.
    Fixture stale(0x110,true);
    stale.tick(1); stale.read(0); stale.tick(4); stale.done();
    stale.now+=20; stale.tick(1); stale.read(complete|(9u<<8));
    stale.failed(Query::Rejected);
    assert(stale.q.view.trace.step==14 && !stale.q.view.sampled);
    Fixture old(0x110,true);
    old.tick(1); old.read(complete); old.failed(Query::Occupied);
    assert(old.sent==1);
    for (unsigned fault=0;fault<6;++fault) {
        Fixture f(0x110,true);
        f.tick(1); f.read(0); f.tick(4);
        if (fault==0) {
            f.now+=Query::budgetMs; f.tick(0); f.failed(Query::Timeout);
            assert(f.q.view.trace.step==12 && !f.q.view.trace.getRx); continue;
        }
        assert(f.notify(complete,1)==Notice::Command);
        f.done(); f.now+=20; f.tick(1); f.read(complete);
        if (fault==1) f.q.cableChanged();
        f.tick(3);
        if (fault==2) assert(f.notify(ack,2)==Notice::External);
        f.done(); f.now+=20; f.tick(1);
        if (fault==3) {
            f.now+=Query::budgetMs; f.tick(0); f.failed(Query::Timeout);
            assert(f.q.view.trace.step==18 && f.q.view.trace.ackRx); continue;
        }
        f.read(ack);
        if (fault==4) f.q.cableChanged();
        if (fault==5) {
            f.tick(2); f.now+=Query::budgetMs-40; f.tick(0); f.failed(Query::Timeout);
            assert(f.q.view.trace.step==4 && !f.q.view.trace.getRx && f.q.view.trace.elapsedMs==4000);
        } else {
            f.tick(0);
            assert(f.sent==5 && f.q.view.phase==View::Expired && !f.q.view.status);
        }
    }
}

// ACK completion can be delivered after the verification READ_BUF has
// left the host, before its reply. Only the explicit handshake can ask
// for one additional post-notification read on each of its two legs.
void crossedAck() {
    using Notice=Query::Notice;
    constexpr uint32_t busy=1u<<28;
    auto begin=[](Fixture &f) { f.tick(1); f.read(0); };
    auto verify=[](Fixture &f, bool get, uint32_t done, int cc, bool duplicate=false, bool early=false) {
        f.tick(get ? 2 : 4);
        if (cc>=0) assert(f.notify(done,unsigned(cc))==Notice::Command);
        f.done(); f.now+=20; f.tick(1);
        if (duplicate) assert(f.notify(done,unsigned(cc))==Notice::Command);
        f.read(done); f.tick(3);
        if (early) assert(f.notify(ack,unsigned(cc))==Notice::Command);
        f.done(); f.now+=20; f.tick(1);
    };
    for (unsigned version=0x110; version<=0x120; version+=0x10) {
        const uint32_t status=complete|((version==0x110 ? 9u : 11u)<<8);
        for (int cc=1; cc<=2; ++cc) for (unsigned first=0; first<4; ++first) {
            Fixture f(version,true);
            begin(f);
            for (unsigned leg=0; leg<2; ++leg) {
                const uint32_t done=leg ? status : complete;
                verify(f,leg,done,cc);
                const auto sampled=f.q.view.sampled;
                assert(f.notify(ack,cc)==Notice::Command);
                f.tick(0);
                f.read(first==0 ? ack : first==1 ? 0 : first==2 ? busy : done);
                assert(f.q.running() && !f.q.view.status && !f.q.view.fresh(f.now));
                f.now+=49; f.tick(0); ++f.now; f.tick(1);
                f.tick(0); f.read(ack);
                assert(f.q.view.sampled==sampled);
                if (!leg) assert(f.q.running() && !sampled && !f.q.view.status);
            }
            assert(f.sent==11 && f.q.view.fresh(f.now) && f.q.view.status==0x40000000);
            assert(f.q.view.trace.reads==7 && f.q.view.trace.notify==4 && f.q.view.generation==1);
            // A subsequent ordinary GET must not inherit the exception.
            assert(f.q.start(f.now)); begin(f); verify(f,true,status,cc);
            assert(f.notify(ack,cc)==Notice::External);
            f.read(ack); f.tick(0);
            assert(f.q.view.phase==View::Expired && !f.q.view.status && f.sent==16);
        }
    }
    for (unsigned leg=0; leg<2; ++leg) {
        const uint32_t done=leg ? complete|(9u<<8) : complete;
        const auto prepare=[&](Fixture &f, int cc=1, bool duplicate=false, bool early=false) {
            begin(f);
            if (leg) { verify(f,false,complete,cc==0 ? 0 : 1); f.read(ack); }
            verify(f,leg,done,cc,duplicate,early);
        };
        const unsigned sent=leg ? 9 : 5;
        for (unsigned fault=0; fault<9; ++fault) {
            Fixture f(0x110,true);
            prepare(f,fault==0 ? -1 : fault==1 ? 0 : 1, fault==2, fault==3);
            if (fault==4) f.q.cableChanged();
            const auto result=f.notify(fault==5 ? ack|2u : ack, fault==6 ? 2 : fault==1 ? 0 : 1,
                                       fault==7 ? 23 : 24, fault==8 ? 1 : 2);
            assert(result==(fault>=7 ? Notice::Malformed : Notice::External));
            f.read(ack); f.tick(0);
            assert(f.q.view.phase==View::Expired && !f.q.view.status && f.sent==sent);
        }
        for (unsigned fault=0; fault<13; ++fault) {
            Fixture f(0x110,true);
            prepare(f);
            assert(f.notify(ack,1)==Notice::Command);
            if (fault==0) assert(f.notify(ack,1)==Notice::External);
            f.read(fault==1 ? ack|2u : ack);
            if (fault==2) assert(f.notify(ack,1)==Notice::External);
            if (fault<=2) { f.failed(Query::Rejected); assert(f.sent==sent); continue; }
            if (fault==3) {
                f.now+=50; f.tick(1,-1); f.now=10+Query::budgetMs;
                f.tick(0); f.failed(Query::Timeout);
                assert(f.q.view.trace.step==(leg ? 9u : 17u) && f.sent==sent);
                continue;
            }
            f.now+=50; f.tick(1);
            if (fault==4) {
                assert(f.notify(ack,1)==Notice::External);
                f.read(ack); f.tick(0);
                assert(f.q.view.phase==View::Expired && !f.q.view.status);
            } else if (fault==5) {
                f.now=10+Query::budgetMs; f.read(ack); f.failed(Query::Timeout);
                assert(f.q.view.trace.elapsedMs==Query::budgetMs && f.q.view.trace.step==(leg ? 10u : 18u));
            } else if (fault==6) { f.done(); f.failed(Query::Protocol); }
            else if (fault==7) { f.data[12]=0x20; f.read(ack); f.failed(Query::Version); }
            else {
                const uint32_t invalid[]={0,busy,done,ack|2u,ack|(1u<<30)};
                f.read(invalid[fault-8]); f.failed(Query::Rejected);
            }
            assert(f.sent==sent+1);
        }
        if (leg) {
            Fixture stale(0x110,true);
            prepare(stale);
            assert(stale.notify(ack,1)==Notice::Command);
            stale.data[36]^=1; // Last byte of the prior 1.1 status changed.
            stale.read(done); stale.failed(Query::Rejected);
            assert(stale.sent==sent);
        }
    }
}

// The bare connector indication has no command bit. An orientation
// reversal during a registered GET or its ACK still revokes that GET.
void reversedPortNotice(unsigned version, unsigned size) {
    using Notice=Query::Notice;
    const uint32_t done=complete|(size<<8);
    for (unsigned cc=1;cc<=2;++cc) for (unsigned edge=0;edge<3;++edge) {
        Fixture f(version);
        f.registeredGet(done);
        auto &v=f.q.view;
        assert(f.notify(done|2,cc)==Notice::Connector);
        auto reverse=[&]() { assert(f.notify(2,3-cc)==Notice::External); };
        if (edge==0) reverse();
        f.read(done|2);
        if (edge==1) reverse();
        // Before the ACK leaves, withdraw its connector bit. Once sent,
        // drain the response without accepting or replaying the status.
        f.tick(edge==2 ? 5 : 3);
        if (edge==2) reverse();
        f.done(); f.now+=20; f.tick(1); f.read(ack);
        f.now+=100; f.tick(0);
        assert(v.phase==View::Expired && !v.status && !v.fresh(f.now) &&
               !v.contract.generation && !v.events.confirmed && f.sent==10);
    }
}

// An ACK with a new port indication can trigger one follow-up only.
// Never turn retries, lost transport replies, or a disconnected cable
// into extra writes or a renewed four-second request budget.
void repeatedChanges(unsigned version, unsigned size) {
    using Notice=Query::Notice;
    const uint32_t done=complete|(size<<8);
    enum { Bare, CommandOnly, Disconnect, Unsent, InFlight, Twice };
    for (unsigned fault=Bare;fault<=Twice;++fault) {
        Fixture f(version);
        const auto start=f.registeredGet(done);
        const auto &v=f.q.view;
        assert(f.notify(done|2,1)==Notice::Connector);
        f.read(done|2); f.tick(5);
        if (fault==Bare) assert(f.notify(2,1)==Notice::Connector);
        else if (fault==CommandOnly) assert(f.notify(ack,1)==Notice::Command);
        else assert(f.notify(ack|2,1)==Notice::Connector);
        f.done(); f.now+=20; f.tick(1);
        if (fault==Unsent) f.now=start+Query::budgetMs-1;
        f.read(ack|2);
        if (fault==Bare || fault==CommandOnly) {
            f.failed(Query::Rejected);
            assert(!v.events.confirmed && f.sent==10);
            continue;
        }
        assert(f.q.running() && v.events.confirmed==1 && !v.status && !v.contract.generation);
        if (fault==Disconnect) f.q.cableChanged();
        f.now+=100;
        if (fault==Disconnect || fault==Unsent) {
            f.tick(0);
            assert(v.phase==View::Expired && !v.status && !v.contract.generation && f.sent==10);
            continue;
        }
        f.tick(2);
        if (fault==InFlight) {
            f.now=start+Query::budgetMs;
            f.tick(0); f.failed(Query::Timeout);
            assert(v.trace.elapsedMs==Query::budgetMs && f.sent==11);
            continue;
        }
        f.done(); f.now+=20; f.tick(1);
        f.read(done|2); f.tick(5);
        assert(f.notify(ack|2,1)==Notice::Connector);
        f.done(); f.now+=20; f.tick(1); f.read(ack|2);
        f.failed(Query::Rejected);
        assert(v.events.indications==2 && v.events.confirmed==1 && f.sent==14);
    }
}

void failureTrace() {
    constexpr uint32_t done = complete | (9u<<8);
    // Fail each transmit or withhold its response. Distinguish delivery
    // from a delayed CCI, including a lost final ACK verification.
    for (unsigned step=1; step<=10; ++step) {
        Fixture f;
        f.tick(1,step==1 ? -2 : 0);
        if (step>=3) { f.read(ack); f.tick(2,step==3 ? -2 : 0); }
        if (step>=5) { f.done(); f.now+=20; f.tick(1,step==5 ? -2 : 0); }
        if (step>=7) { f.read(done); f.tick(3,step==7 ? -2 : 0); }
        if (step>=9) { f.done(); f.now+=20; f.tick(1,step==9 ? -2 : 0); }
        if (!(step&1)) { f.now=10+Query::budgetMs; f.tick(0); }
        f.failed(step&1 ? Query::Send : Query::Timeout);
        const auto &t=f.q.view.trace;
        assert(t.step==step && t.elapsedMs==f.now-10);
        assert(t.reads==(step>=7 ? 2u : step>=3 ? 1u : 0u));
        assert(t.cci==(step>=7 ? done : step>=3 ? ack : 0u));
        assert(t.getRx==(step>=5) && t.ackRx==(step>=9) && !t.notify);
        // Late replies, cable events and a subsequent link abort cannot
        // rewrite the original error or cause any additional sends.
        const auto old=t;
        f.now+=100; f.read(0); f.done(); f.notify(); f.q.stop(Query::Link);
        f.failed(step&1 ? Query::Send : Query::Timeout);
        assert(!memcmp(&old,&t,sizeof t) && f.sent==step/2);
    }
    Fixture stalled;
    stalled.get();
    stalled.notify(done,1);
    stalled.notify(2,1);  // external, well-formed
    stalled.notify(done,3); // malformed
    stalled.notify(done,1,24,1); // A17 frame size, wrong type
    stalled.notify(ack,1,23); // truncated, preserve last full frame
    stalled.read(1u<<28);
    stalled.now+=50; stalled.tick(1); stalled.read(0);
    stalled.now+=50; stalled.tick(1); stalled.read(1u<<28);
    stalled.now+=Query::budgetMs; stalled.tick(0); stalled.failed(Query::Timeout);
    const auto &t=stalled.q.view.trace;
    assert(t.step==5 && t.reads==4 && t.notify==2 && t.cci==(1u<<28));
    assert(t.bellType==1 && t.bellCci==done);
    assert(t.getRx && !t.ackRx && t.elapsedMs==Query::budgetMs+120);
    Fixture malformed;
    malformed.get(); malformed.read(done); malformed.tick(3);
    const uint8_t error[16]={0x0b,0x80,0,0,1,0,0,0,0x12,0,0,0,1};
    assert(malformed.q.receive(error,sizeof error,malformed.now));
    malformed.failed(Query::Protocol);
    assert(malformed.q.view.trace.step==8 && !malformed.q.view.trace.ackRx);
    Fixture reset;
    reset.get(); reset.read(done); reset.verify(); reset.read(ack);
    assert(reset.q.view.fresh(reset.now) && reset.q.start(reset.now));
    reset.tick(1); reset.now=UINT64_MAX; reset.read(done); reset.failed(Query::Timeout);
    const auto &r=reset.q.view.trace;
    assert(r.elapsedMs==UINT32_MAX && r.step==2 && !r.cci && !r.getRx && !r.ackRx && !r.reads && !r.notify);
    assert(!r.bellType && !r.bellCci);
    Fixture abort;
    abort.get(); abort.read(done); abort.verify(); abort.read(ack);
    abort.q.stop(Query::Link); abort.failed(Query::Link);
    const auto &a=abort.q.view.trace;
    assert(!a.step && !a.elapsedMs && !a.cci && !a.getRx && !a.ackRx && !a.reads && !a.notify);
}
// NX729J's UCSI notification carries a CCI and Nubia's cable orientation.
// Neither field supplies MESSAGE_IN or pays any part of the ACK debt.
void nubiaNotices(unsigned version, unsigned size) {
    using Notice=Query::Notice;
    const uint32_t done=complete|(size<<8);
    for (unsigned cc=0;cc<=2;++cc) {
        Fixture f(version);
        f.tick(1); f.read(0); f.tick(2);
        assert(f.notify(done,cc)==Notice::Command);
        f.tick(0); f.done();
        assert(f.notify(complete,cc)==Notice::Command);
        f.now+=20; f.tick(1);
        assert(f.notify(done,cc)==Notice::Command);
        assert(f.q.running() && !f.q.view.status);
        f.read(done); f.tick(3);
        assert(f.notify(ack,cc)==Notice::Command);
        f.tick(0); f.done();
        assert(f.notify(ack,cc)==Notice::Command);
        f.now+=20; f.tick(1);
        assert(!f.q.view.status && f.q.running());
        f.read(ack);
        assert(f.q.view.fresh(f.now) && f.q.view.status==0x40000000 && f.sent==5);
        assert(f.notify(done,cc)==Notice::External && f.q.view.phase==View::Expired);
    }
    // A notice matching the GET never authorizes an invalid READ_BUF.
    Fixture shortReply(version);
    shortReply.get();
    assert(shortReply.notify(done,1)==Notice::Command);
    shortReply.read(done-0x100); shortReply.failed(Query::Rejected);
    Fixture badAck(version);
    badAck.get(); badAck.read(done); badAck.tick(3);
    assert(badAck.notify(ack,2)==Notice::Command);
    badAck.done(); badAck.now+=20; badAck.tick(1);
    badAck.read(ack|2u); badAck.failed(Query::Rejected);

    // Even with clean subsequent reads, a change, wrong completion,
    // orientation swap, or malformed indication vetoes publication.
    struct Case { uint32_t cci,cc; unsigned len; uint8_t type; Notice expected; };
    const Case cases[]={
        {2,1,24,2,Notice::External}, {done|2,1,24,2,Notice::External},
        {done|ack,1,24,2,Notice::External}, {done|(1u<<30),1,24,2,Notice::External},
        {done-0x100,1,24,2,Notice::External}, {1u<<28,1,24,2,Notice::External},
        {0,1,24,2,Notice::External}, {done,3,24,2,Notice::Malformed},
        {done,0x100,24,2,Notice::Malformed}, {done,UINT32_MAX,24,2,Notice::Malformed},
        {done,1,23,2,Notice::Malformed}, {done,1,24,1,Notice::Malformed}
    };
    for (auto row : cases) {
        Fixture f(version);
        f.get();
        assert(f.notify(row.cci,row.cc,row.len,row.type)==row.expected);
        f.read(done); f.verify(); f.read(ack);
        assert(f.q.view.phase==View::Expired && !f.q.view.status && f.sent==5);
    }
    for (unsigned fault=0;fault<7;++fault) {
        Fixture f(version);
        f.get();
        const unsigned first=fault==4 ? 0 : 1;
        assert(f.notify(done,first)==Notice::Command);
        if (fault==0) assert(f.notify(ack,1)==Notice::External); // ACK during GET
        f.read(done); f.tick(3);
        if (fault==1) assert(f.notify(done,1)==Notice::External); // GET during ACK
        if (fault==2) assert(f.notify(ack|2,1)==Notice::External);
        if (fault==3) assert(f.notify(ack,2)==Notice::External);
        if (fault==4) assert(f.notify(ack,1)==Notice::External);
        if (fault==5) assert(f.notify(ack,0)==Notice::External);
        f.done(); f.now+=20; f.tick(1);
        if (fault==6) assert(f.notify(ack,1)==Notice::External); // after final read was queued
        f.read(ack);
        assert(f.q.view.phase==View::Expired && !f.q.view.status && f.sent==5);
        assert(f.q.start(f.now));
        f.get(); assert(f.notify(done,2)==Notice::Command);
        f.read(done); f.verify(); f.read(ack);
        assert(f.q.view.fresh(f.now));
    }
}
}
int main() {
    retireDpEdge();
    rawStatus();
    crossedAck();
    failureTrace();
    firstNotifications();
    // An unplug conflicts with an online PMIC reading. A stable empty
    // connector or a phone supplying its own hub is not a contradiction.
    View port{};
    port.phase=View::Ready;
    assert(port.invalidatesSupply(1) && !port.invalidatesSupply(0));
    for (unsigned i=0;i<16;++i) {
        port.status=(1u<<19)|(1u<<i);
        const bool affectsPower=i==1 || i==2 || i==6 || i==7 || i==9 ||
                                i==11 || i==12 || i==14 || i==15;
        assert(port.invalidatesSupply(1)==affectsPower && port.invalidatesSupply(0)==affectsPower);
    }
    port.status=(1u<<19)|(1u<<20);
    assert(!port.invalidatesSupply(0));
    for(auto version=0x110u;version<=0x120u;version+=0x10) {
        unsigned size=version==0x110 ? 9 : 11;
        nubiaNotices(version,size);
        reversedPortNotice(version,size);
        repeatedChanges(version,size);
        Fixture s(version);
        s.get();
        s.read(1u<<28); s.tick(0); s.now+=50; s.tick(1);
        s.read(complete | (size<<8)); s.verify();
        assert(!s.q.view.fresh(s.now) && !s.q.view.invalidatesSupply(1));
        s.read(ack);
        assert(s.q.view.invalidatesSupply(1) && !s.q.view.invalidatesSupply(0));
        assert(s.q.view.status==0x40000000 && s.q.view.fresh(s.now) &&
               !s.q.view.fresh(s.now-21) && !s.q.view.fresh(s.now+View::validMs));
        s.notify(); assert(s.q.view.phase==View::Expired && !s.q.view.status);
        assert(!s.q.view.invalidatesSupply(1));
        assert(s.q.start(s.now) && s.q.view.generation==2);
        // WRITE_BUF completion can precede the new CCI. Never send
        // another GET or ACK while the prior result is still visible.
        const uint32_t done=complete|(size<<8);
        Fixture lag(version);
        lag.tick(1); lag.read(ack); lag.tick(2); lag.done();
        lag.now+=20; lag.tick(1);
        auto deferred=[&](uint32_t previous) {
            lag.read(previous);
            assert(lag.q.running() && !lag.q.view.status);
            lag.now+=49; lag.tick(0); ++lag.now; lag.tick(1);
        };
        deferred(ack); deferred(ack);
        lag.read(done);
        const auto measured=lag.now;
        lag.verify();
        deferred(done); deferred(done);
        lag.read(ack);
        assert(lag.q.view.fresh(lag.now) && lag.q.view.status==0x40000000 &&
               lag.q.view.sampled==measured && lag.sent==9);
        // A different message, even past the status word, is not a
        // delayed ACK. Never publish the preceding cable in that case.
        for(unsigned i=0;i<size;++i) {
            Fixture other(version);
            other.get(); other.read(done); other.verify();
            other.data[28+i]^=1;
            assert(other.q.receive(other.data,sizeof other.data,other.now));
            other.failed(Query::Rejected);
        }
        Fixture unsolicited(version);
        unsolicited.get(); unsolicited.read(ack); unsolicited.failed(Query::Rejected);
        constexpr uint32_t transitions[]={0u,1u<<28};
        for (uint32_t cleared : transitions) {
            Fixture replay(version);
            replay.get(); replay.read(done); replay.verify();
            replay.read(cleared); replay.now+=50; replay.tick(1);
            replay.read(done); replay.failed(Query::Rejected);
        }
        Fixture swapped(version);
        swapped.get(); swapped.read(done); swapped.verify(); swapped.read(done);
        swapped.q.cableChanged(); swapped.now+=50; swapped.tick(1); swapped.read(ack);
        assert(swapped.q.view.phase==View::Expired && !swapped.q.view.status);
        Fixture stuck(version);
        stuck.get(); stuck.read(done); stuck.verify();
        while(stuck.now<10+Query::budgetMs) {
            stuck.read(done);
            assert(stuck.q.running() && !stuck.q.view.status);
            stuck.now+=50;
            if(stuck.now<10+Query::budgetMs) stuck.tick(1);
        }
        stuck.tick(0); stuck.failed(Query::Timeout);
        for(unsigned i=0;i<=16;++i) {
            if (i==size) continue;
            Fixture bad(version);
            bad.get(); bad.read(complete | (i<<8)); bad.failed(Query::Rejected);
        }
    }
    for(unsigned i=0;i<32;++i) {
        if (i!=29) {
            Fixture a; a.tick(1); a.read(1u<<i); a.failed(Query::Occupied);
        }
        Fixture b; b.get(); b.read(complete | (9u<<8)); b.verify();
        b.read(ack ^ (1u<<i));
        if (i!=29) b.failed(Query::Rejected);
        else assert(b.q.running() && !b.q.view.status);
    }
    Fixture late; late.get(); late.now+=Query::budgetMs;
    late.read(complete | (9u<<8)); late.failed(Query::Timeout);
    Fixture clock; clock.tick(1); --clock.now; clock.tick(0); clock.failed(Query::Timeout);
    Fixture invalid(0x200); invalid.tick(1); invalid.read(0); invalid.failed(Query::Version);
    Fixture refused; refused.tick(1,-1); refused.tick(0); refused.now+=50;
    refused.tick(1,-2); refused.failed(Query::Send);
    assert(!refused.q.expireUnsent());
    Fixture broken; broken.tick(1,-1); broken.q.stop(Query::Link);
    assert(!broken.q.expireUnsent()); broken.failed(Query::Link);
    Fixture backwards; backwards.tick(1,-1); --backwards.now;
    backwards.tick(0); backwards.failed(Query::Timeout);
    // No READ_BUF was accepted, or its idle response was consumed but
    // GET was never queued. Neither case leaves an ambiguous transaction.
    for (unsigned idle=0;idle<=1;++idle) {
        Fixture f;
        if (idle) { f.tick(1); f.read(0); }
        f.tick(idle ? 2 : 1,-1);
        f.now+=Query::budgetMs;
        f.tick(0);
        assert(f.q.view.phase==View::Expired && !f.q.view.status && !f.q.view.error &&
               f.sent==idle && f.q.start(f.now) && f.q.view.generation==2);
        f.get(); f.read(complete|(9u<<8)); f.verify(); f.read(ack);
        assert(f.q.view.fresh(f.now) && f.q.view.status==0x40000000);
    }
    // Once the transport has accepted a request, timeouts must remain
    // terminal, even if only the ACK is still waiting for FIFO space.
    for (unsigned step=0;step<4;++step) {
        Fixture f;
        f.tick(1);
        if (step>=1) { f.read(0); f.tick(2); }
        if (step>=2) { f.done(); f.now+=20; f.tick(1,step==2 ? -1 : 0); }
        if (step==3) { f.read(complete|(9u<<8)); f.tick(3,-1); }
        assert(!f.q.expireUnsent() && f.q.running());
        f.now+=Query::budgetMs; f.tick(0); f.failed(Query::Timeout);
    }
    Fixture overlap; overlap.get(); overlap.read(complete | (9u<<8)); overlap.notify();
    overlap.verify(); overlap.read(ack); assert(overlap.q.view.phase==View::Expired);
    // A notice can precede the delayed idle CCI, arrive between that CCI
    // and GET, or interrupt a GET waiting for a transmit intent.
    for (unsigned when=0; when<3; ++when) {
        Fixture changed;
        changed.tick(1);
        if (when==0) {
            changed.notify();
            assert(!changed.q.start(changed.now)); // still owe one READ_BUF response
        }
        changed.read(when==1 ? ack : 0);
        if (when==2) changed.tick(2,-1);
        if (when) changed.notify();
        changed.now+=50;
        changed.tick(0);
        assert(changed.sent==1 && changed.q.view.phase==View::Expired && !changed.q.view.status);
        assert(changed.q.start(changed.now) && changed.q.view.generation==2);
        changed.get(); changed.read(complete | (9u<<8)); changed.verify(); changed.read(ack);
        assert(changed.q.view.fresh(changed.now));
    }
    Fixture occupied; occupied.tick(1); occupied.notify(); occupied.read(2); occupied.failed(Query::Occupied);
    Fixture pending; pending.tick(1); pending.notify(); pending.now+=Query::budgetMs;
    pending.read(0); pending.failed(Query::Timeout);
    Fixture raced; raced.get(); raced.read(complete | (9u<<8)); raced.verify(); raced.notify();
    raced.read(ack); assert(raced.q.view.phase==View::Expired && !raced.q.view.status);
    Fixture corrupt; corrupt.tick(1); corrupt.data[60]=1;
    corrupt.read(0); corrupt.failed(Query::Protocol);
    for(unsigned i=0;i<64;++i) {
        Fixture bad; bad.tick(1);
        if (i<4) assert(!bad.q.receive(bad.data,i,bad.now));
        else {bad.read(0,i); bad.failed(Query::Protocol);}
    }
    Fixture other; other.tick(1); other.data[0]=0x0a;
    assert(!other.q.receive(other.data,64,other.now) && other.q.running());
    other.done(); other.failed(Query::Protocol);
    // A disconnect can arrive before, during or after every exchange.
    // Never publish the former host even when the final ACK succeeds.
    for (unsigned edge=0; edge<=10; ++edge) {
        Fixture f;
        unsigned at=0;
        auto event=[&]() { if(at++==edge) f.q.cableChanged(); };
        event();
        if(f.q.running()) { f.tick(1); event(); f.read(0); event(); }
        if(f.q.running()) {
            f.tick(2); event(); f.done(); event(); f.now+=20;
            f.tick(1); event(); f.read(complete | (9u<<8)); event();
            f.tick(3); event(); f.done(); event(); f.now+=20;
            f.tick(1); event(); f.read(ack); event();
        }
        assert(f.q.view.phase==View::Expired && !f.q.view.status && !f.q.view.fresh(f.now) &&
               !f.q.view.contract.generation);
        assert(f.sent==(edge==0 ? 0u : edge<=2 ? 1u : 5u));
        assert(f.q.start(f.now) && f.q.view.generation==2);
    }
}
