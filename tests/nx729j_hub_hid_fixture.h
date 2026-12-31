// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NxHubHid.h"
#include <assert.h>
#include <string.h>
using namespace nx_usb::xhci;
using namespace nx_usb::xhci::hid;

static HubConfig config() {
    uint8_t h[]{9,2,25,0,1,1,0,0xc0,10};
    uint8_t d[]{9,2,25,0,1,1,0,0xc0,10,9,4,0,0,1,9,0,1,0,7,5,0x81,3,2,0,12};
    HubConfig c;
    assert(HubConfig::parse(h,d,sizeof d,3,1,c));
    return c;
}
static HubDetails hub(unsigned n) {
    HubDetails h;
    uint8_t d[]{9,0x29,uint8_t(n),9,0,50,0,0,255};
    assert(HubDetails::parse(d,sizeof d,3,config(),h));
    return h;
}

struct Child {
    unsigned speed=Low,mps=8,slot=0,features=0;
    unsigned key=0,mouse=0;
    uint8_t cfg[128]{},input[8]{};
    unsigned bootCount=0,interfaceIds[2]{},endpoints[2]{};
    bool association=false;
    int size=0;
    unsigned ep=0,reportReads=0,reportProtocols=0;
    bool enhanced=false;
    static constexpr uint8_t scroll[]={
        5,1,9,2,0xa1,1,0x85,7,9,1,0xa1,0,
        5,9,0x19,1,0x29,5,0x15,0,0x25,1,0x75,1,0x95,5,0x81,2,
        0x75,3,0x95,1,0x81,3,
        5,1,9,0x30,9,0x31,9,0x38,0x15,0x81,0x25,0x7f,
        0x75,8,0x95,3,0x81,6,0xc0,0xc0
    };
    unsigned mouseInterface() const {
        for (unsigned j=0;j<bootCount;++j) if (endpoints[j]==0x82) return interfaceIds[j];
        return 255;
    }
    void wheel() {
        assert(mouseInterface()!=255);
        enhanced=true;
        unsigned off=association?9+23+8:9+25*mouseInterface();
        assert(cfg[off+7]==2 && cfg[off+15]==0x22);
        cfg[off+16]=uint8_t(sizeof scroll);
    }
    void descriptor(unsigned index,unsigned n,uint8_t *out) {
        assert(index==mouseInterface() && n<=512);
        ++reportReads;
        if (enhanced) {
            assert(n==sizeof scroll);
            memcpy(out,scroll,n);
        } else {
            assert(n==(association?49u:63u));
            memset(out,0,n);
        }
    }
    void init(unsigned protocols,unsigned rate=Low) {
        speed=rate; mps=rate==Low?8:rate==Full?16:64;
        uint8_t h[]{9,2,9,0,0,1,0,0x80,25};
        memcpy(cfg,h,9);
        bootCount=0; association=false;
        for (unsigned p=1;p<=2;++p) if (p&protocols) {
            interfaceIds[bootCount]=cfg[4];
            endpoints[bootCount++]=0x80+p;
            uint8_t i[]{9,4,cfg[4],0,1,3,1,uint8_t(p),0,9,0x21,0x11,1,0,1,0x22,63,0,
                        7,5,uint8_t(0x80+p),3,8,0,10};
            memcpy(cfg+cfg[2],i,sizeof i);
            cfg[2]+=sizeof i;
            ++cfg[4];
        }
    }
    void initReceiver() {
        // Synthetic full-speed receiver. Vendor interrupt pair, then a
        // HID association with boot mouse, boot keyboard and media keys.
        // The two selected interfaces are deliberately in reverse DCI order.
        const uint8_t body[]={
            9,2,115,0,4,1,0,0x80,50,
            9,4,0,0,2,0xff,1,1,0, 7,5,0x05,3,32,0,1, 7,5,0x85,3,32,0,1,
            8,0x0b,1,3,3,0,0,0,
            9,4,1,0,1,3,1,2,0, 9,0x21,0x11,1,0,1,0x22,49,0, 7,5,0x82,3,8,0,10,
            9,4,2,0,1,3,1,1,0, 9,0x21,0x11,1,0,1,0x22,63,0, 7,5,0x81,3,8,0,10,
            9,4,3,0,1,3,0,0,0, 9,0x21,0x11,1,0,1,0x22,74,0, 7,5,0x83,3,16,0,10
        };
        static_assert(sizeof body==115 && sizeof body<=sizeof cfg,"receiver configuration");
        memcpy(cfg,body,sizeof body);
        speed=Full; mps=16; association=true;
        bootCount=2; interfaceIds[0]=1; interfaceIds[1]=2;
        endpoints[0]=0x82; endpoints[1]=0x81;
    }
    void packet(unsigned endpoint,int length,unsigned a,unsigned b=0,unsigned c=0) {
        ep=endpoint;size=length;
        input[0]=uint8_t(a); input[1]=uint8_t(b); input[2]=uint8_t(c);
    }
};
struct Sink {
    bool open[32][3]{};
    uint8_t key[8]{},mouse[3]{};
    unsigned failAttach=0,calls=0,reports=0,closed=0;
    bool failed=false;
    bool attach(uint64_t generation,unsigned id,unsigned proto) {
        assert(generation==123 && id>0 && id<32 && id!=16 && (proto==1 || proto==2) && !open[id][proto]);
        if (++calls==failAttach) return false;
        open[id][proto]=true;return true;
    }
    bool report(uint64_t gen,unsigned id,unsigned proto,const uint8_t *data,unsigned n) {
        assert(gen==123 && open[id][proto] && n==(proto==Keyboard?8u:3u));
        ++reports;
        memcpy(proto==Keyboard?key:mouse,data,n);
        return !failed;
    }
    void detach(uint64_t gen,unsigned id,unsigned proto) {
        assert(gen==123 && open[id][proto]);
        uint8_t *p=proto==Keyboard?key:mouse;
        for (unsigned i=0;i<(proto==Keyboard?8u:3u);++i) assert(!p[i]);
        open[id][proto]=false;
        ++closed;
    }
};
