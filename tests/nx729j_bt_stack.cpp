// SPDX-License-Identifier: GPL-2.0-only
// Run the pinned QcaBluetooth startup against the NX729J storage callbacks
// and an in-memory controller. Never write the supplied A17 FAT image.
#include "NxBtSession.h"
#include "NxBtStorage.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

namespace {
#include "Callbacks.inc"
struct Link {
    qbt *core=nullptr;
    FatVolume volume{};
    NxBtSha256 digest=nullptr;
    static inline uint8_t scratch[220428]{},expected[220428]{};
    uint8_t frame[259]{},response[64]{};
    unsigned sent=0,expect=0,have=0,rx=0,part=0,packets=0,acks=0,received=0;
    unsigned board=0,fault=0,mtu=0,baud=115200,clocks=0,opens=0,closes=0;
    uint64_t now=1000000,busy=0,switched=0;
    int bad=0,allocations=0;
    bool flow=true,address=false,reset=false,patched=false,bid=false,nvm=false;
    static constexpr uint8_t testAddress[6]={2,4,8,16,32,64};
    unsigned le16(const uint8_t *p) { return p[0]+256u*p[1]; }
    void check(bool ok,int line) { if (!ok && !bad) bad=line; }
#define EXPECT(test) check((test),__LINE__)
    int get(const char *name,const uint8_t **bytes,size_t *n) {
        const int rc=firmware(nullptr,name,bytes,n);
        if (rc) return rc;
        EXPECT(!expect && *n>=4 && *n<=sizeof(expected) && *bytes==scratch);
        if (bad) return -EIO;
        sent=0; expect=unsigned(*n); ++part;
        memcpy(expected,*bytes,*n);
        EXPECT(expected[0]==part && part<=2 && baud==3200000);
        if (part==2) {
            EXPECT(patched && bid);
            // Independently allow only the Linux baud rate and in-band
            // sleep edits to tags 17/27 in the copy on its way to UART.
            unsigned tags=0;
            for (unsigned i=4;i<expect;) {
                if (expect-i<12) return -EIO;
                const unsigned id=le16(expected+i), n=le16(expected+i+2);
                if (!n || n>expect-i-12) return -EIO;
                if (id==17 && n>=3) { expected[i+12]|=128;expected[i+13]=17;tags|=1; }
                if (id==27) { expected[i+12]|=1;tags|=2; }
                i+=n+12;
            }
            EXPECT(tags==3);
        }
        return 0;
    }
    void command() {
        EXPECT(!rx && have>=4 && frame[0]==1 && have==4u+frame[3]);
        const auto op=le16(frame+1);
        auto p=frame+4;
        unsigned len=1;
        memset(response,0,sizeof response);
        response[0]=4; response[1]=14; response[3]=1;
        response[4]=frame[1]; response[5]=frame[2];
        auto r=response+6;
        if (op==0xfc00) {
            r[1]=p[0]; len=2;
            if (p[0]==0x19) {
                EXPECT(baud==115200 && !part && flow && have==5);
                r[2]=12; r[3]=fault==1?0x21:0x19;
                r[7]=0xfb; r[8]=0x43; r[10]=2;
                r[12]=2; r[13]=0x17; r[14]=0x40; len=15;
                if (fault==11) r[9]=0x10; // same Linux ROM suffix, other ROM
                if (fault==12) r[13]=0x0c;
                if (fault==13) len=16;
                if (fault==14) len=14;
                if (fault==2) return;
            } else if (p[0]==0x1e) {
                unsigned bytes=p[1];
                EXPECT(expect>sent && bytes && bytes<=243 && bytes+6==have &&
                       bytes<=expect-sent && flow && baud==3200000 && now>=switched+5000000);
                if (bad) return;
                EXPECT(!memcmp(p+2,expected+sent,bytes));
                sent+=bytes; ++packets;
                if (sent==expect) {
                    expect=0;
                    if (part==1) patched=true;
                    else nvm=true;
                    if (fault==3 && part==1) return;
                    if (fault==4 && part==2) r[1]=0x1d;
                } else if (part==1) {
                    if (packets%101!=0) return;
                    r[0]=0x10; // asynchronous non-final TLV progress
                }
                ++acks;
            } else if (p[0]==0x23) {
                EXPECT(patched && !nvm && !expect && part==1 && have==5 && !bid);
                bid=true; r[2]=2; r[3]=uint8_t(board>>8); r[4]=uint8_t(board);
                len=fault==5?4:fault==9?6:5;
                if (fault==6) r[0]=1;
                if (fault==10) return;
                if (fault==15) r[1]=0x19;
            } else if (p[0]==0x20) {
                EXPECT(reset && nvm);
                r[2]=3; memcpy(r+3,"HMT",3); len=6;
            } else EXPECT(false);
        } else if (op==0xfc48) {
            EXPECT(baud==115200 && have==5 && !flow && p[0]==17);
        } else if (op==0xfc17) {
            EXPECT(nvm && have==6 && p[0]==0x14 && !p[1]);
            if (fault==7) r[0]=1;
        } else if (op==0x0c03) {
            EXPECT(nvm && have==4); reset=true;
        } else if (op==0x1009) { EXPECT(reset); len=7; }
        else if (op==0xfc14) {
            EXPECT(reset && have==10 && !memcmp(p,testAddress,6));
            address=true;
        } else if (op==0xfc08) EXPECT(address && have==4);
        else if (op==0x200c) EXPECT(address && have==6);
        else EXPECT(false);
        response[2]=uint8_t(len+3);rx=len+6;
    }
    void tx(uint8_t value) {
        if (!have && value>=0xfc && value<=0xfe) {
            if (value==0xfd) { EXPECT(!rx); response[0]=0xfc;rx=1; }
            return;
        }
        if (have>=sizeof frame) {EXPECT(false);return;}
        frame[have++]=value;
        if (have>=4 && have==4u+frame[3]) { command();have=0; }
    }
    void pump() {
        if (bad) { qbt_fail(core,-EIO); return; }
        if (!rx || busy>now) return;
        for (unsigned at=0;at<rx;) {
            const unsigned take=rx-at>mtu?mtu:rx-at;
            size_t n=qbt_receive(core,response+at,take);
            if (n!=take) { EXPECT(false);return; }
            at+=take;
        }
        rx=0;
    }
    void wait(uint64_t until) {
        if (until>busy && busy>now) until=busy;
        if (until<=now) until=now+1000;
        now=until;
    }
    qbt_platform platform() {
        qbt_platform p{};
        p.context=this;
        p.allocate=[](void *c,size_t n) { ++static_cast<Link*>(c)->allocations;return calloc(1,n); };
        p.release=[](void *c,void *v,size_t) { --static_cast<Link*>(c)->allocations;free(v); };
        p.now_ns=[](void *c) {return static_cast<Link*>(c)->now;};
        p.uart_write=[](void *c,const uint8_t *s,size_t n)->size_t {
            auto &l=*static_cast<Link*>(c);
            if (l.busy>l.now) return 0;
            if (n>l.mtu) n=l.mtu;
            for (unsigned i=0;i<n;++i) l.tx(s[i]);
            l.busy=l.now+(n*10000000000ULL+l.baud-1)/l.baud;
            return n;
        };
        p.uart_drained=[](void *c){auto &l=*static_cast<Link*>(c);return l.now>=l.busy;};
        p.uart_speed=[](void *c,uint32_t b) {
            auto &l=*static_cast<Link*>(c);
            l.check(b==3200000 && !l.flow && l.now>=l.busy,__LINE__);
            if (l.fault==8) return -EIO;
            l.baud=b;l.switched=l.now;return 0;
        };
        p.uart_flow=[](void *c,bool yes) {static_cast<Link*>(c)->flow=yes;return 0;};
        p.clock=[](void *c,bool yes) {
            ++static_cast<Link*>(c)->clocks;
            return clockVote(nullptr,yes);
        };
        p.pump=[](void *c){static_cast<Link*>(c)->pump();};
        p.wait_until=[](void *c,uint64_t t){static_cast<Link*>(c)->wait(t);};
        p.receive=[](void *c,const uint8_t *data,size_t n) {
            auto &l=*static_cast<Link*>(c);
            const uint8_t reply[]={4,14,4,1,12,32,0};
            l.check(n==sizeof(reply) && !memcmp(data,reply,n),__LINE__);
            ++l.received;
            return n;
        };
        p.firmware_get=[](void *c,const char *name,const uint8_t **bytes,size_t *n) {
            return static_cast<Link*>(c)->get(name,bytes,n);
        };
        p.firmware_put=firmwarePut;
        return p;
    }
    int run(unsigned *details) {
        auto ops=platform();
        core=qbt_create(&ops);
        if (!core) return -ENOMEM;
        const int boot=bootWithFirmware(core,testAddress);
        qbt_info info{};qbt_get_info(core,&info);
        qbt_stats stats{};qbt_get_stats(core,&stats);
        EXPECT(opens==1 && closes==1 && nxFirmware.session.idle() && flow);
        if (!boot) {
            EXPECT(patched && bid && nvm && reset && address && !expect && part==2);
            EXPECT(info.state==2 && !info.error && info.baud==3200000 && !strcmp(info.firmware,"HMT"));
            EXPECT(stats.tlv_sent==packets && stats.tlv_acks==acks && !stats.tlv_final_status);
            qbt_set_service(core,true);
            // Let IBS go idle, then send a synthetic LE scan-disable.
            // No air interface, address of an actual peer, or scan data.
            now+=3000000000ULL;
            for (unsigned i=0;i<5;++i) {pump();qbt_step(core);now+=1000000;}
            EXPECT(clocks);
            const uint8_t command[]={1,12,32,2,0,0};
            EXPECT(!qbt_transmit(core,command,sizeof command));
            for (unsigned i=0;i<64 && !received;++i) {pump();qbt_step(core);now+=1000000;}
            qbt_get_stats(core,&stats);
            EXPECT(received==1 && stats.discovery.sent[QBT_LE_SCAN_ENABLE]==1 &&
                   stats.discovery.replied[QBT_LE_SCAN_ENABLE]==1 && !stats.clock_sleeps);
            EXPECT(!qbt_shutdown(core));
        }
        qbt_destroy(core);core=nullptr;
        EXPECT(!allocations);
        const unsigned results[]={part,packets,acks,unsigned(patched),unsigned(bid),unsigned(nvm),
                                  unsigned(address),baud,received,clocks,unsigned(bad)};
        memcpy(details,results,sizeof results);
        return boot;
    }
#undef EXPECT
};
static Link *active;
}
extern "C" int nx_bt_storage_open(NxBtStorage *s) {
    if (!active || active->opens++) return EBUSY;
    *s={&active->volume,active->digest,active->scratch,sizeof active->scratch,active};
    return 0;
}
extern "C" void nx_bt_storage_close(NxBtStorage *s) {
    if (active && s->mount==active) ++active->closes;
    *s={};
}
extern "C" int nx_stack(FatRead read,uint64_t bytes,NxBtSha256 sha,unsigned board,
                        unsigned fault,unsigned mtu,unsigned *details) {
    if (!read || !sha || !mtu || mtu>259 || !details || active) return -EINVAL;
    Link local{};
    auto *l=&local;
    active=l;
    l->digest=sha;l->board=board;l->fault=fault;l->mtu=mtu;
    int rc=fat_mount(&l->volume,bytes,read,nullptr)?-EIO:l->run(details);
    active=nullptr;
    return rc;
}
