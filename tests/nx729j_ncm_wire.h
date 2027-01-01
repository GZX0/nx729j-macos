// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inject USB transactions into the reviewed DWC3 engine running over
// the board's register and PMIC guard. No manually inserted link events.
#include "nx729j_ncm_fixture.h"
#include <stdio.h>
static void networkWire(unsigned speed,unsigned faultCase) {
    using namespace sm8750usb::dwc3;
    using namespace nx_ncm_test;
    namespace ntb=sm8750usb::ncm;
    using Layout=sm8750usb::Layout;
    using Dev=pc::Peripheral<OnlineIo,Channel>;
    static uint8_t pool[dma::kBytes+2*dma::kTableBytes];
    auto *bytes=reinterpret_cast<uint8_t *>((uintptr_t(pool)+16383)&~uintptr_t(16383));
    auto *root=reinterpret_cast<uint64_t *>(bytes+dma::kBytes);
    reset();sink=8;sm=0x19;misc=faultCase&1?0xab:0xa9;
    memset(bytes,0xa5,dma::kBytes);
    pc::Frame proof{};
    {
        Port p;
        assert(p.prepare() && !p.networkOnly() &&
            proof.capture([&](uint64_t a,uint32_t &v){return p.readPhysical(a,v);}));
        allocated=mapped=dropped=released=0;
    }
    struct Owner {bool lease=true;unsigned n=0;pc::Activity snap{};} s{};
    pc::Backend b{&s,misc,proof,{bytes,dma::kBytes,root,dma::kTableBytes},
        {6,0x80000000,0x1000090000000,dma::kSid,dma::kIova,dma::kBytes,0x80a03020,0x38001,
         0xff44,0xc01027,0x1f303,1},
        [](void *,dma::Window w,const dma::Config &c){return w.data && w.tables && c.generation==6;},
        [](void *p,dma::Window,const dma::Config &,bool running){
            auto &o=*static_cast<Owner *>(p);assert(running==(o.n==4));++o.n;return true;},
        [](void *p){return static_cast<Owner *>(p)->lease;},
        [](void *p,const pc::Activity &t){static_cast<Owner *>(p)->snap=t;},true};
    Guard g;
    Dev d{};
    auto &ch=d.pipe();
    if (faultCase==0) {assert(!d.start(b) && !d.activity().writes && !allocated);return;}
    assert(ch.prepare(g.sync()));
    if (faultCase==1) {b.network=false;assert(!d.start(b) && !d.activity().writes && !allocated);return;}
    if (faultCase==2) {sm=0x39;assert(!d.start(b) && !d.activity().writes);return;}
    if (faultCase==3) {core(0xc308)^=1;assert(!d.start(b) && !d.activity().writes);return;}
    assert(d.start(b) && s.n==4 && s.snap.network && !s.snap.node && !ch.inUse());
    unsigned pos=0;
    auto event=[&](uint32_t e,bool ok=true) {
        memcpy(bytes+pos,&e,4); pos=(pos+4)%Layout::kEventBytes;
        core(GEVNTCOUNT)=4;
        assert(d.poll()==ok && !core(GEVNTCOUNT));
    };
    auto trb=[&](unsigned ep) {
        auto *t=reinterpret_cast<uint32_t *>(bytes+Layout::kTrbs+32*ep);
        assert(t[3]&TRB_HWO);
        return t;
    };
    auto done=[&](unsigned ep,unsigned residual=0,bool ok=true) {
        auto *t=trb(ep); t[3]&=~TRB_HWO; t[2]=residual;
        event((ep<<1)|(EPT_XFER_COMPLETE<<6),ok);
    };
    auto setup=[&](unsigned type,unsigned request,unsigned value,unsigned index,unsigned len) {
        uint8_t u[]={uint8_t(type),uint8_t(request),uint8_t(value),uint8_t(value>>8),
            uint8_t(index),uint8_t(index>>8),uint8_t(len),uint8_t(len>>8)};
        memcpy(bytes+Layout::kSetup,u,8);
        done(0);
    };
    auto status=[&](unsigned ep) {
        event((ep<<1)|EPT_XFER_NOT_READY<<6|EP0_NOTREADY_STATUS<<12);done(ep);
    };
    auto receive=[&](unsigned type,unsigned req,unsigned value,unsigned len,unsigned actual) {
        setup(type,req,value,0,len);
        assert((trb(1)[2]&0xffffff)==actual && trb(1)[0]==dma::kIova+Layout::kEp0);
        done(1);status(0);
    };
    const auto *ep0=bytes+Layout::kEp0;
    event(1|DEVT_RESET<<8);
    core(DSTS)=speed;
    event(1|DEVT_CONNECT_DONE<<8);
    receive(0x80,6,0x100,64,18);
    assert(ntb::rd16(ep0+8)==0x1209 && ntb::rd16(ep0+10)==1 && ntb::rd16(ep0+12)==0x101);
    setup(0,5,42,0,0);status(1);
    receive(0x80,6,0x303,255,20);
    for (unsigned i=0;i<9;++i) assert(ep0[2+i*2]=="NX729JNCM"[i]);
    receive(0x80,6,0x305,255,26);
    for (unsigned i=0;i<12;++i) assert(ep0[2+i*2]=="024E58729A02"[i]);
    for (unsigned kind=2;kind<=7;kind+=5) {
        receive(0x80,6,kind<<8,255,94);
        assert(ep0[4]==2 && ep0[1]==kind && ep0[2]==94 && ep0[14]==13);
        unsigned seen=0,interfaces=0;
        for (unsigned i=0;i<94;i+=ep0[i]) {
            assert(ep0[i] && ep0[i]+i<=94);
            if (ep0[i+1]==4) {
                if (!interfaces) assert(ep0[i+2]==0 && ep0[i+5]==2 && ep0[i+6]==13);
                else assert(ep0[i+2]==1 && ep0[i+3]==interfaces-1 && ep0[i+5]==10 && ep0[i+7]==1);
                ++interfaces;
            }
            if (ep0[i+1]!=5) continue;
            const unsigned addr=ep0[i+2],size=ntb::rd16(ep0+i+4);
            assert(addr==(seen?seen==1?2u:0x82u:0x81u));
            assert(size==(seen?((!speed)==(kind==2)?512u:64u):16u));
            ++seen;
        }
        assert(seen==3 && interfaces==3);
    }
    const auto stalled=[&](unsigned type,unsigned req,unsigned value,unsigned idx,unsigned n) {
        setup(type,req,value,idx,n);
        assert(trb(0)[0]==dma::kIova+Layout::kSetup && !ch.lineOpen());
    };
    stalled(0x21,0x22,1,0,0);
    stalled(0xa1,ntb::GET_NTB_PARAMETERS,0,0,28);
    setup(0,9,1,0,0);status(1);
    assert(core(DALEPENA)==0xb && s.snap.configured && !ch.lineOpen() && !s.snap.open);
    stalled(0x21,0x22,1,0,0); // ACM DTR is not an NCM request
    stalled(0x01,11,2,1,0);
    stalled(0x00,11,1,1,0);
    stalled(0x21,ntb::SET_NTB_FORMAT,1,0,0);
    stalled(0x21,ntb::SET_NET_ADDRESS,0,0,6);
    receive(0xa1,ntb::GET_NTB_PARAMETERS,0,28,28);
    assert(ntb::rd16(ep0)==28 && ntb::rd16(ep0+2)==1 &&
        ntb::rd32(ep0+4)==BlockSize && ntb::rd32(ep0+16)==BlockSize && ntb::rd16(ep0+26)==32);
    receive(0xa1,ntb::GET_NET_ADDRESS,0,6,6);assert(!memcmp(ep0,Peer,6));
    for (unsigned test=0;test<4;++test) {
        setup(0x21,ntb::SET_NTB_INPUT_SIZE,0,0,8);
        assert(trb(0)[0]==dma::kIova+Layout::kEp0);
        ntb::wr32(bytes+Layout::kEp0,test==1?32:4096);
        ntb::wr32(bytes+Layout::kEp0+4,test==2?0x10002:2);
        done(0,test?56:60);
        if (test==3) status(1);
        receive(0xa1,ntb::GET_NTB_INPUT_SIZE,0,4,4);
        assert(ntb::rd32(ep0)==(test==3?4096u:BlockSize));
    }
    setup(0x21,ntb::SET_ETHERNET_PACKET_FILTER,0x0c,0,0);status(1);
    setup(1,11,1,1,0);assert(!ch.lineOpen() && core(DALEPENA)==0x3b);status(1);
    const unsigned rate=speed?12000000:480000000;
    assert(ch.lineOpen() && !ch.inUse() && s.snap.net.bps==rate);
    assert(ch.attach(3) && ch.enable(true) && d.poll() && s.snap.node && s.snap.open);
    assert(trb(3)[0]==dma::kIova+Layout::kNetNotify && (trb(3)[2]&0xffffff)==16);
    auto *msg=bytes+Layout::kNetNotify;
    assert(msg[0]==0xa1 && msg[1]==42 && !ntb::rd16(msg+4) && ntb::rd32(msg+8)==rate);
    done(3);assert((trb(3)[2]&0xffffff)==8 && msg[0]==0xa1 && !msg[1] && msg[2]==1);done(3);
    assert(trb(4)[0]==dma::kIova+Layout::kNetOut && (trb(4)[2]&0xffffff)==BlockSize);
    uint8_t tmp[FrameSize]{};
    Packet inbound{};
    auto *ntbOut=bytes+Layout::kNetOut;
    for (unsigned turn=0;turn<50;++turn) {
        ntb::NtbWriter writer;writer.begin(ntbOut,BlockSize);
        for (unsigned i=0;i<3;++i) {
            const auto len=i==0?42u:i==1?1514u:123u;
            echo(ntbOut+writer.offset(),false,len,3*turn+i);writer.add(len);
        }
        unsigned total=writer.finish(uint16_t(turn));
        done(4,BlockSize-total);
        for (unsigned i=0;i<3;++i) {
            const auto len=i==0?42u:i==1?1514u:123u;
            echo(tmp,false,len,3*turn+i);
            assert(ch.input(inbound) && len==inbound.size && !memcmp(tmp,inbound.bytes,len));
            echo(tmp,true,len,3*turn+i);assert(ch.output(inbound.epoch,tmp,len));
        }
        assert(!ch.input(inbound) && d.poll());
        for (unsigned block=0;block<2;++block) {
            assert(trb(5)[0]==dma::kIova+Layout::kNetIn);
            const auto *p=bytes+Layout::kNetIn;
            unsigned j=block?2:0;
            auto result=ntb::parseNtb16(p,trb(5)[2]&0xffffff,[&](unsigned at,unsigned len){
                assert(len==(j==0?42u:j==1?1514u:123u));echo(tmp,true,len,3*turn+j++);
                assert(!memcmp(p+at,tmp,len));
            });
            assert(!result.error && result.datagrams==(block?1u:2u) && ntb::rd16(p+6)==2*turn+block);
            done(5);
        }
    }
    const auto &report=d.activity();
    assert(report.net.tx==150 && report.net.rx==150 && report.inBlocks==100 && report.outBlocks==50 &&
        !report.badBlocks && report.notifications==2 && !report.net.blocked && !report.net.full);
    const auto old=ch.current();assert(old);
    switch(faultCase) {
    case 4:
        setup(1,11,0,1,0);status(1);assert(!ch.lineOpen() && core(DALEPENA)==0xb);
        receive(0xa1,ntb::GET_NTB_INPUT_SIZE,0,4,4);assert(ntb::rd32(ep0)==BlockSize);
        setup(1,11,1,1,0);status(1);assert(ch.inUse() && ch.current()!=old && !ch.output(old,tmp,123));
        setup(0,9,0,0,0);status(1);assert(!ch.inUse() && !s.snap.configured);break;
    case 5:
        event(1|DEVT_RESET<<8);assert(!ch.inUse() && !s.snap.configured);break;
    case 6:
        s.lease=false;assert(!d.poll());break;
    case 7:
        memset(ntbOut,0,BlockSize);
        for (unsigned i=0;i<8;++i) done(4,BlockSize-100,i!=7);
        assert(d.activity().badBlocks==8 && d.activity().net.rx==150);break;
    case 8: done(4,BlockSize+1,false);break;
    case 9: event(1|DEVT_DISCONNECT<<8,false);break;
    case 10: ch.shutdown(11);assert(!d.poll());break;
    case 11: assert(ch.enable(false));ns+=500000000;assert(!d.poll());break;
    }
    const auto ended=d.halt();
    if (!ended || s.snap.node || s.n!=6)
        fprintf(stderr,"HS=%u branch=%u stage=%u status=%u n=%u node=%u stopped=%u pending=%u ctrl=%08x\n",
            speed,faultCase,s.snap.stage,s.snap.error,s.n,s.snap.node,ended,core(GEVNTCOUNT),core(DCTL));
    assert(ended && !ch.lineOpen() && !ch.current() && !g.held && g.signals &&
        s.n==6 && s.snap.halted && s.snap.stage==pc::Restored && !s.snap.node);
}
static void networkCases() {
    for (unsigned code=0;code<4;++code) if (code!=2)
        for (unsigned i=0;i<12;++i) networkWire(code,i);
}
