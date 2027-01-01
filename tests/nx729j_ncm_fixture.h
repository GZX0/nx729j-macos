// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NxNcm.h"
namespace nx_ncm_test {
using namespace nx_usb::ncm;
struct Guard {
    bool held=false;
    unsigned signals=0;
    Sync sync() {
        return {this,
            [](void *p){auto &g=*static_cast<Guard *>(p);assert(!g.held);g.held=true;},
            [](void *p){auto &g=*static_cast<Guard *>(p);assert(g.held);g.held=false;},
            [](void *p){auto &g=*static_cast<Guard *>(p);assert(g.held);++g.signals;}};
    }
};
static inline void ether(uint8_t *p,bool toHost,unsigned type) {
    memcpy(p,toHost?Peer:Device,6);memcpy(p+6,toHost?Device:Peer,6);
    p[12]=uint8_t(type>>8);p[13]=uint8_t(type);
}
static inline void echo(uint8_t *p,bool toHost,unsigned n,unsigned seq=0) {
    assert(n>=42 && n<=FrameSize);
    ether(p,toHost,0x0800);
    memset(p+14,0,n-14);
    p[14]=0x45;p[16]=uint8_t((n-14)>>8);p[17]=uint8_t(n-14);
    p[22]=255;p[23]=1;
    p[26]=p[30]=169;p[27]=p[31]=254;p[28]=p[32]=72;
    p[29]=toHost?9:12;p[33]=toHost?12:9;
    p[34]=toHost?0:8;p[40]=uint8_t(seq>>8);p[41]=uint8_t(seq);
    for (unsigned i=42;i<n;++i) p[i]=uint8_t(i^seq);
    // L3 checksums are handled by the host stacks. Compute them in the
    // test anyway so the fixture represents an actual ICMP exchange.
    const auto sum=[](uint8_t *s,unsigned bytes,unsigned off){
        unsigned v=0;
        for (unsigned i=0;i<bytes;i+=2) v+=256u*s[i]+(i+1<bytes?s[i+1]:0);
        while (v>65535) v=(v>>16)+(v&65535);
        v=65535-v;s[off]=uint8_t(v>>8);s[off+1]=uint8_t(v);
    };
    sum(p+14,20,10);sum(p+34,n-34,2);
}
} // namespace nx_ncm_test
