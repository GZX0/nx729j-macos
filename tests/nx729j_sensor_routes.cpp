// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxSensorRoutes.h"
#include <assert.h>

namespace {
using namespace nx_rpc;
struct Bus {
    Capture::Stream routes[Capture::slots]{};
    unsigned sctlr[Capture::banks]{};
    Capture survey(int alter=-1,int round=1) const {
        Capture c{};
        for (int n=0;n<4;++n) {
            for (int i=0;i<105;++i) {
                auto r=routes[i];
                if (n==round && i==alter) r.smr^=1;
                if (n==round && i+105==alter) r.s2cr^=2;
                c.route(i,r.smr,r.s2cr);
            }
            for (int i=0;i<70;++i) c.context(i,sctlr[i]^(n==round && i+210==alter));
        }
        return c;
    }
    Snapshot get() const {
        Snapshot s{};
        assert(survey().describe(s));
        return s;
    }
};
}
int main() {
    Bus b{};
    Snapshot s=b.get();
    assert(!s.active && !s.inactive && !s.partial && !s.peer && !s.sameBank);
    for (unsigned i=0;i<5;++i) {
        const unsigned bank=69-i;
        b.sctlr[bank]=1;
        b.routes[2*i]={0x80801003u+i,bank};
        b.routes[2*i+1]={0x80001063u+i,bank};
        s=b.get();
        assert(s.active==((8u<<(3*i))-1) && s.sameBank==(2u<<i)-1 && !s.wide && !s.peer);
        assert(!s.bypass && !s.inactive && !s.fault && !s.multiple && !s.partial);
    }
    for (int round=0;round<4;++round) for (int i=0;i<280;++i) {
        auto bad=b.survey(i,round);
        assert(!bad.describe(s) && !s.active && !s.partial);
    }
    Capture shortCapture{};
    assert(!shortCapture.describe(s));
    shortCapture.route(1,0,0);
    assert(shortCapture.changed);
    auto over=b.survey();
    over.route(0,0,0);
    assert(!over.describe(s));
    for (uint32_t id=0;id<32768;++id) {
        // Independent full-width mask check over all 15 sensor streams.
        for (unsigned i=0;i<5;++i) for (unsigned j=0;j<3;++j) {
            const unsigned offsets[]={0x1003,0x1083,0x1063};
            const unsigned sid=offsets[j]+i;
            Capture::Stream exact{0x80000000|id,0}, both{0x80800000|id,0}, wide{0xffff0000,0};
            assert(exact.matches(sid)==(id==sid));
            assert(both.matches(sid)==(id==sid || id==(sid^128)));
            assert(wide.matches(sid));
            assert(!wide.local(i));
            assert(exact.local(i)==(id==0x1003+i || id==0x1083+i || id==0x1063+i));
            assert(both.local(i)==(id==0x1003+i || id==0x1083+i));
        }
    }
    b.routes[0]={0x80001003,69};
    b.routes[104]={0x80001083,69};
    s=b.get();
    assert(s.active==0x7fff && s.sameBank==31 && !s.peer && !s.wide);
    b.routes[104].s2cr=68;
    s=b.get();
    assert(s.peer==0x3a && s.sameBank==30 && !s.wide);
    b.routes[104].s2cr=0x10000;
    b.routes[0].s2cr=0x20000;
    b.sctlr[69]=0;
    s=b.get();
    assert(s.active==0x7ff8 && s.inactive==4 && s.bypass==2 && s.fault==1 && !s.peer);
    b.routes[11]={0x80001063,0x20000};
    b.routes[12]={0x00801004,68};
    b.routes[13]={0,68};
    s=b.get();
    assert(s.multiple==4 && s.fault==1 && !s.inactive && s.peer==0x38 && s.partial && s.staged==0x18);
    b.routes[14]={0x80801063,65}; // a stream outside cb10 also matches
    b.routes[15]={0x80001064,66};
    b.routes[16]={0x80000062,65};
    s=b.get();
    assert(s.multiple==0x24 && s.wide==4 && (s.peer&0x7000)==0x7000);
    b={};
    b.routes[104]={0xffff0000,0x10000};
    s=b.get();
    assert(s.wide==0x7fff && s.bypass==0x7fff && !s.multiple && !s.active);
    b.routes[104]={0x80001003,70};
    assert(!b.survey().describe(s));
    b.routes[104]={0x80001003,0x30000};
    assert(!b.survey().describe(s));
    b.routes[104]={0x80009003,0x10000};
    assert(!b.survey().describe(s));
    b.routes[104]={0,0x20000};
    assert(!b.get().partial);
}
