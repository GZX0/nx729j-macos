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
    explicit Fixture(unsigned version=0x110) {
        data[12]=uint8_t(version);
        data[13]=uint8_t(version>>8);
        data[14]=0xff; // reserved bytes are not part of the version
        assert(q.start(now) && !q.start(now));
    }
    void tick(unsigned expected,int rc=0) {
        q.tick(now,[&](const uint8_t *p,unsigned n) {
            assert(expected);
            uint8_t want[64]={0x0b,0x80,0,0,1};
            want[8]=expected==1 ? 0x11 : 0x12;
            if (expected!=1) {
                want[20]=expected==2 ? 0x12 : 4;
                want[22]=expected==2 ? 1 : 2;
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
    void notify() {
        const uint8_t p[24]={0x0b,0x80,0,0,2,0,0,0,0x13};
        assert(q.receive(p,sizeof p,now));
    }
    void get() {
        tick(1); tick(0); read(0); tick(2); done();
        tick(0); now+=20; tick(1);
    }
    void verify() {
        tick(3); notify(); done(); notify(); now+=20; tick(1);
    }
    void failed(Query::Error error) {
        assert(q.view.phase==View::Failed && q.view.error==error && !q.view.status);
        assert(!q.start(now+10));
        tick(0);
    }
};
}
int main() {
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
        assert(f.q.view.phase==View::Expired && !f.q.view.status && !f.q.view.fresh(f.now));
        assert(f.sent==(edge==0 ? 0u : edge<=2 ? 1u : 5u));
        assert(f.q.start(f.now) && f.q.view.generation==2);
    }
}
