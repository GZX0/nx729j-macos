// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "nx729j_ncm_fixture.h"
using namespace nx_ncm_test;

static void put(uint8_t *p,unsigned v) {p[0]=uint8_t(v);p[1]=uint8_t(v>>8);}
static void block() {
    uint8_t data[BlockSize+2]{};
    auto nth=[&]() {
        memset(data,0,sizeof data);
        memcpy(data,"NCMH",4);put(data+4,12);put(data+10,12);
        memcpy(data+12,"NCM0",4);put(data+16,16);
        put(data+20,28);put(data+22,42);echo(data+28,true,42);
    };
    nth();assert(valid(data,70) && valid(data,73) && !valid(nullptr,70));
    for (unsigned n=0;n<70;++n) assert(!valid(data,n));
    put(data+8,70);
    assert(valid(data,BlockSize) && !valid(data,BlockSize+1));
    // Exhaust every possible offset and length of a 42-byte frame, NDP
    // and NTH. The reference is a manually constructed 70-byte block.
    for (unsigned field=0;field<10;++field) {
        unsigned offsets[]={0,2,4,8,10,12,14,16,20,22};
        auto *p=data+offsets[field];
        const unsigned original=p[0]+256*p[1];
        for (unsigned v=0;v<65536;++v) {
            put(p,v);
            assert(valid(data,70)==(v==original || (!v && offsets[field]==8) ||
                (offsets[field]==22 && v>=14 && v<42)));
        }
        put(p,original);
    }
    put(data+10,12);
    for (unsigned i=0;i<8;++i) {
        const unsigned o=12+16*i;
        memcpy(data+o,"NCM0",4);
        put(data+o+4,16);put(data+o+6,i==7?0:o+16);
        put(data+o+8,160+64*i);put(data+o+10,64);put(data+o+12,0);put(data+o+14,0);
    }
    assert(valid(data,70)==false);
    put(data+8,672);assert(valid(data,672));
    put(data+130,12);assert(!valid(data,672)); // cyclic
    put(data+130,0);put(data+20,128);assert(!valid(data,672)); // later table
    put(data+20,161);assert(!valid(data,672)); // neighboring frame
    put(data+20,160);assert(valid(data,672));
    nth();put(data+16,12+4*32);
    for (unsigned i=0;i<32;++i) {
        put(data+20+4*i,160+42*i);put(data+22+4*i,42);
    }
    put(data+148,0);put(data+150,0);
    assert(valid(data,160+42*32));
    put(data+148,160+42*32);put(data+150,42);
    assert(!valid(data,160+42*33));
    put(data+16,12+4*33);assert(!valid(data,160+42*33));
    nth();put(data+16,20);put(data+20,32);put(data+28,80);put(data+30,56);
    assert(!valid(data,160)); // entry after the terminator
    nth();put(data+24,0);put(data+26,1);assert(!valid(data,70));
    nth();put(data+22,1515);assert(!valid(data,BlockSize));
    put(data+22,1514);assert(valid(data,BlockSize));
}
static void frames(bool toHost) {
    uint8_t data[FrameSize]{};
    auto ok=[&](unsigned n){return scoped(data,n,toHost);};
    echo(data,toHost,FrameSize);
    assert(ok(FrameSize) && !ok(FrameSize+1) && !scoped(data,FrameSize,!toHost));
    for (unsigned i=0;i<FrameSize;++i) assert(!ok(i));
    data[26]=192;assert(!ok(FrameSize));data[26]=169;
    data[30]=10;assert(!ok(FrameSize));data[30]=169;
    data[20]=32;assert(!ok(FrameSize));data[20]=64;
    data[34]=5;assert(!ok(FrameSize)); // ICMP redirect
    data[23]=6;data[46]=0x50;assert(ok(FrameSize));
    data[46]=0;assert(!ok(FrameSize));
    data[23]=17;data[34]=0x13;data[36]=0x57;data[38]=5;data[39]=200;
    assert(ok(FrameSize));data[36]=0;data[37]=68;assert(!ok(FrameSize));
    memset(data,0,sizeof data);
    ether(data,toHost,0x0806);
    auto *a=data+14;
    a[1]=1;a[2]=8;a[4]=6;a[5]=4;a[7]=1;
    a[24]=169;a[25]=254;a[26]=42;a[27]=27;
    memcpy(a+8,data+6,6);memset(data,0xff,6);
    assert(ok(42) && !ok(41));a[7]=2;assert(!ok(42));
    memcpy(a+14,a+24,4);assert(ok(42));a[24]=10;assert(!ok(42));
    a[24]=169;a[8]^=2;assert(!ok(42));

    memset(data,0,sizeof data);ether(data,toHost,0x86dd);
    a[0]=0x60;a[5]=24;a[6]=58;a[7]=255;
    a[8]=a[24]=a[48]=254;a[9]=a[25]=a[49]=128;a[23]=1;a[39]=a[63]=2;
    a[40]=128;assert(ok(78) && !ok(77));
    a[40]=134;assert(!ok(78)); // no RA
    a[40]=137;assert(!ok(78)); // no redirection
    a[6]=6;a[52]=0x50;assert(ok(78));a[52]=0;
    a[6]=17;a[40]=55;a[42]=66;a[45]=24;assert(ok(78));
    a[40]=2;a[41]=35;assert(!ok(78)); // no DHCPv6
    a[6]=58;a[40]=135;a[41]=0;
    assert(ok(78));a[7]=128;assert(!ok(78));a[7]=255;
    memset(a+8,0,32);
    data[0]=data[1]=0x33;data[2]=data[5]=0;data[3]=data[4]=0;
    a[24]=0xff;a[25]=2;a[35]=1;a[36]=data[2]=0xff;a[39]=data[5]=2;
    assert(ok(78));a[63]=3;assert(!ok(78));a[63]=2;
    a[40]=136;a[35]=0;a[36]=data[2]=0;a[39]=data[5]=1;
    assert(!ok(78));a[8]=254;a[9]=128;a[23]=42;assert(ok(78));
    a[8]=0x20;assert(!ok(78));
}
static void queues() {
    Channel c{};
    Packet p{};
    assert(!c.prepare({}) && !c.current() && !c.attach(1) && !c.input(p) && !c.enable(true));
    Guard g;
    assert(c.prepare(g.sync()) && !c.prepare(g.sync()));
    c.netLink(true,480000000);
    assert(c.lineOpen() && !c.inUse() && !c.current() && !c.netRxSpace());
    assert(!c.attach(0) && !c.attach(65536) && c.attach(3) && !c.attach(2));
    assert(c.enable(true) && c.inUse() && c.netRxSpace()==BlockSize);
    uint8_t frame[FrameSize]{},out[FrameSize]{};
    const auto lease=c.current();assert(lease);
    for (unsigned n=0;n<4000;++n) {
        const unsigned len=42+(149u*n)%(FrameSize-41);
        echo(frame,true,len,n);assert(c.output(lease,frame,len));
        assert(!c.netTxNext(out,len-1) && c.netTxNext(out,len)==len && !memcmp(out,frame,len));
        echo(frame,false,len,n);assert(c.netRxFrame(frame,len));
        assert(c.input(p) && p.epoch==lease && p.size==len && !memcmp(p.bytes,frame,len));
        assert(!c.input(p) && !c.netTxNext(out,len));
    }
    assert(c.view().rx==4000 && c.view().tx==4000 && !c.view().cleared);
    echo(frame,true,1514);assert(!c.netRxFrame(frame,1514));
    for (unsigned i=0;i<21;++i) assert(c.output(lease,frame,1514));
    assert(!c.output(lease,frame,1514));
    echo(frame,false,1514);
    for (unsigned i=0;i<21;++i) assert(c.netRxFrame(frame,1514));
    assert(!c.netRxFrame(frame,1514) && !c.netRxSpace());
    c.netRxDone();
    const auto signals=g.signals;
    c.netLink(false,0);
    assert(c.view().cleared==42 && c.view().full==2 && c.view().blocked==1 && g.signals>signals);
    c.netLink(true,12000000);
    assert(c.current() && c.current()!=lease && !c.netTxNext(out,1514) && !c.input(p));
    echo(frame,true,1514);assert(!c.output(lease,frame,1514) && c.output(c.current(),frame,1514));
    assert(c.enable(false) && !c.netTxNext(out,1514) && !c.netRxSpace() && c.enable(true));
    assert(!c.netTxNext(out,1514) && c.view().cleared==43);
    c.netLink(true,500000000);
    assert(c.view().reason==98 && !c.inUse() && !c.enable(true));
    c.stop();assert(c.view().reason==98 && !c.current() && !g.held);
}
int main() {block();frames(true);frames(false);queues();return 0;}
