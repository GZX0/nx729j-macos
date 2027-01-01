// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxHub.h"
#include "NxHostDma.h"
#include "NxHostPath.h"
#include "nx729j_usb_fixture.h"
using namespace nx_usb::xhci;

enum Fault { ok, missingLease, stale, tablet, tablesDamaged, notHalted, stuckStart, stuckStop,
             overcurrent, unplugged, noPower, wrongSpeed, notU0, noReset, lostCsc, latePr,
             lostWire, detach, otherOc, changedPort, fatal, oldCompletion, badSlot, badPointer,
             badHigh, failed, timedOut, wrongEp, residual, eventData, shortData, wrongState,
             notHub, wrongProtocol, wrongPacket, staleCycle, flood, badPort, droppedStore, crcrZero,
             badLength, noConfig, staleRing, slowTrain, dropTraining, multiTT, noTT,
             shortHeader, oldHeader, largeConfig, changedConfig, badEndpoint, outEndpoint,
             badCompanion, changedBody, badAlternate, invalidPower, zeroConfig, excessIface, bosPrefix, bosRate, bosShort, bosChange };

// Match the Linux 6.18 xHCI SuperSpeed descriptors, but deliberately
// number the 10 Gbit/s RX/TX sublinks differently from the root port.
static void makeBos(uint8_t *p) {
    const uint8_t wire[]={
        5,15,50,0,3, 7,16,2,2,0,0,0,
        10,16,3,0,8,0,3,0,0,0,
        28,16,10,0,35,0,0,0,4,0x11,0,0,
        0x34,0,5,0, 0xb4,0,5,0, 0x39,0x40,10,0, 0xb9,0x40,10,0
    };
    for (unsigned i=0;i<sizeof wire;++i) p[i]=wire[i];
}

// The model publishes SID 0x40 using the same Wire ATOSNS fixture as
// nx729j_usb_stream.cpp. Only the xHC side sees its separate 32 KiB view.
struct Bus : WireIo {
    static constexpr unsigned op=0x40, ir=0x820, db=0x1000, ext=0x2000;
    static constexpr unsigned port1=op+0x400, port2=port1+16;
    uint32_t regs[0x8000/4]{};
    Area mem{data};
    Config cfg{};
    Stream<WireIo> stream{static_cast<WireIo &>(*this)};
    // Supplied by a PD dock with a two-lane DP allocation. The phone
    // remains a data host despite being the power sink.
    nx_qmp::Route path{nx_qmp::Mode::Usb3Dp2,nx_qmp::Data::Host,true,false,7,11,0x406b0000};
    nx_qmp::Contact cc{11,0x406b0000,0xab,2,0,0x39,true};
    Fault fault;
    unsigned selected, companion, speed, root, stride, requestedPads;
    unsigned nread=0, nwrite=0, bells=0, event=0, resets=0, elapsed=0, barriers=0;
    unsigned badRead=0, badWrite=0, lostAt=0, goneAt=0, calls=0, epochs=0;
    bool cable=true, running=false, active=false, usb3;
    bool addressedBos=false,afterSuper=false,pairedSlots=false,mediaSlots=false;
    Bus(Fault f=ok, unsigned id=3, bool reverse=false, unsigned ctx=64, unsigned pads=2, unsigned ticket=1)
        : fault(f), speed(id), stride(ctx), requestedPads(pads), usb3(id!=3) {
        grant.generation=ticket;
        assert(build(*this,window,console,cfg)==Status::Ok);
        assert(stream.attach({1,2},window,cfg,true));
        assert(stream.state()==StreamState::Mapped);
        if (fault==tablesDamaged) tables[1024+5]^=0x1000;
        if (fault==tablet) at(0x804)=0x80000000;
        if (fault==missingLease) lease=false;
        if (fault==stale) cable=false;
        root=(usb3!=reverse)?2:1;
        selected=root==1?port1:port2;
        companion=root==1?port2:port1;
        reg(0)=0x01100040; reg(4)=0x02000110; reg(8)=pads<<27;
        reg(16)=(ext<<14)|(ctx==64?4:0); reg(20)=db; reg(24)=0x800;
        reg(ext)=0x02000402; reg(ext+4)=0x20425355; reg(ext+8)=0x101+reverse; reg(ext+12)=3;
        reg(ext+16)=0x03100002; reg(ext+20)=0x20425355; reg(ext+24)=0x20000102-reverse;
        reg(ext+28)=7; reg(ext+32)=0x00050134; reg(ext+36)=0x000a4135;
        reg(op+4)=fault==notHalted?0:1; reg(op+8)=1;
        reg(selected)=0x020201|(usb3?2|speed<<10:7<<5);
        reg(companion)=0x20201;
        if (fault==overcurrent) reg(selected)|=8;
        if (fault==unplugged) reg(selected)&=~1u;
        if (fault==noPower) reg(selected)&=~512u;
        if (fault==notU0) reg(selected)|=3u<<5;
        if (fault==slowTrain || fault==dropTraining) reg(selected)=0x2e0;
        if (fault==wrongSpeed && usb3) reg(selected)=(reg(selected)&~0x3c00u)|(6u<<10);
        if (fault==otherOc) reg(companion)|=1u<<20;
    }
    uint32_t &reg(unsigned off) { assert(!(off&3) && off<sizeof regs); return regs[off/4]; }
    bool owned(Window w,const Config &c) {
        if (++calls==lostAt) lease=false;
        return lease && w.data==data && w.tables==tables && c.generation==grant.generation && c.sid==0x40 &&
               c.ttbr0==cfg.ttbr0 && c.dataPa==cfg.dataPa && at(0x804)==0x80000040 &&
               at(0xc04)==2 && at(cb)==0xc01027 && !at(cb+0x58);
    }
    bool current(const nx_qmp::Route &r,Link link) {
        assert(lease);
        if (++epochs==goneAt) cable=false;
        return cable && r==path && (link==Link::Usb3)==usb3;
    }
    void delayUs(unsigned us) {
        assert(lease && us && us<=10000);
        elapsed+=us;
        if ((fault==slowTrain || fault==dropTraining) && elapsed==12000)
            reg(selected)=fault==dropTraining?0x2e0:0x020203|(speed<<10);
        else if (fault==dropTraining && elapsed>=3000) reg(selected)=0x2e1;
        assert(elapsed<1500000);
    }
    void fence() { ++barriers; }
    bool load32(unsigned off,uint32_t &v) {
        assert(lease && (cable || off==op || off==op+4));
        v=reg(off);
        if (off==op+0x18 && fault==crcrZero) v=0;
        if (off==op+0x18 && v && fault==staleRing) v^=4096;
        return ++nread!=badRead;
    }
    void push(unsigned a,unsigned b,unsigned c,unsigned d) {
        assert(event<256);
        const unsigned e=0x4000+16*event++;
        assert(!mem.get(e+12));
        mem.trb(e,a,b,c,d);
    }
    void checkLayout() {
        assert(reg(op+0x30)==0x90000000 && !reg(op+0x34) && reg(op+0x38)==(pairedSlots?5u:mediaSlots?2u:1u));
        assert(reg(op+0x18)==0x90003001 && !reg(op+0x1c));
        assert(reg(ir+8)==1 && reg(ir+16)==0x90000900 && reg(ir+24)==0x90004000);
        assert(!reg(ir) && !reg(ir+20) && !reg(ir+28));
        assert(mem.get(0)==(requestedPads?0x90000800u:0u) && !mem.get(4));
        assert(mem.get(8)==0x90002000 && mem.get(0x900)==0x90004000 && mem.get(0x908)==256);
        for (unsigned i=0;i<requestedPads;++i) {
            assert(mem.get(0x800+8*i)==0x90007000+4096*i && !mem.get(0x804+8*i));
            assert(!mem.get(0x7000+4096*i));
        }
        assert(!mem.get(0x1fffc) && !mem.get(0x400c) && !mem.get(0x500c));
    }
    void commandEvent() {
        assert(bells==1 || bells==2 || bells==3 || bells==(fault==notHub?5u:addressedBos?9u:7u));
        const unsigned off=(afterSuper?0x3030:0x3000)+16*(bells>3?3:bells-1);
        const unsigned cmd=mem.get(off+12);
        const unsigned type=(cmd>>10)&63;
        assert((cmd&1) && !mem.get(off+4) && !mem.get(off+8));
        assert(type==(bells==1?23: bells==2?9: bells==3?11:10));
        assert((cmd>>24)==unsigned(bells>=3));
        if (bells==2) assert(((cmd>>16)&31)==(usb3?7:3));
        if (bells==3) {
            assert(mem.get(off)==0x90001000 && !mem.get(inCtx) && mem.get(inCtx+4)==3);
            const unsigned slot=inCtx+stride, ep=slot+stride;
            assert(mem.get(slot)==((1u<<27)|(speed<<20)) && mem.get(slot+4)==(root<<16));
            assert(mem.get(ep+4)==((usb3?512u:64u)<<16|38) && mem.get(ep+8)==(afterSuper?0x900050f1u:0x90005001u));
            assert(!mem.get(ep+12) && mem.get(ep+16)==8);
            mem.put(outCtx,mem.get(slot)); mem.put(outCtx+4,mem.get(slot+4));
            mem.put(outCtx+12,fault==wrongState?1:0x10000001);
            mem.put(outCtx+stride,1);
            active=true;
        } else assert(!mem.get(off));
        if (bells>3) active=false;
        if (bells==1) {
            if (fault==fatal) reg(op+4)|=0x1000;
            if (fault==lostWire) lease=false;
            if (fault==detach) cable=false;
            if (fault==changedPort) reg(selected)|=1u<<17;
            if (fault==timedOut) return;
            for (unsigned i=0; i<(fault==flood?5u:2u); ++i)
                push((fault==badPort?3:i?root:3-root)<<24,0,1u<<24,(34<<10)|1);
        }
        const unsigned slot=fault==badSlot?2:unsigned(bells!=1);
        push(0x90000000+off+(fault==oldCompletion && bells==2?-16:0),fault==badHigh,
             (fault==failed?5u:1u)<<24,(slot<<24)|(33<<10)|unsigned(fault!=staleCycle));
    }
    void transferEvent() {
        if (addressedBos && bells>=7) {
            assert(active && usb3 && (bells==7 || bells==8));
            const unsigned off=0x5000+48*(bells-4);
            const unsigned total=speed==5?50:22, bytes=bells==7?5:total;
            assert(mem.get(off)==0x0f000680 && mem.get(off+4)==bytes<<16);
            assert(mem.get(off+8)==8 && mem.get(off+12)==0x30841);
            assert(mem.get(off+16)==0x90006000 && !mem.get(off+20) && mem.get(off+24)==bytes);
            assert(mem.get(off+28)==0x10c05 && mem.get(off+44)==0x1021);
            for (unsigned i=0;i<256;++i) assert(!data[0x6000+i]);
            uint8_t wire[50]{};
            makeBos(wire);
            if (speed==4) {wire[2]=22; wire[4]=2;}
            if (bells==8 && fault==bosPrefix) ++wire[4];
            if (fault==bosRate) wire[44]=wire[48]=5;
            for (unsigned i=0;i<bytes;++i) data[0x6000+i]=wire[i];
            if (fault==bosChange && bells==8) reg(selected)|=1u<<17;
            push(0x90000000+off+32,0,(fault==bosShort && bells==8)?0x0d000001:0x01000000,0x01018001);
            return;
        }
        assert(bells>=4 && bells<=6 && active);
        const bool multi=fault==multiTT || fault==badAlternate;
        const unsigned total=usb3?31:multi?41:25;
        const unsigned off=(afterSuper?0x50f0:0x5000)+48*(bells-4), n=bells==4?18: bells==5?9:total;
        assert(mem.get(off)==(bells==4?0x01000680u:0x02000680u) && mem.get(off+4)==n<<16);
        assert(mem.get(off+8)==8 && mem.get(off+12)==0x30841);
        assert(mem.get(off+16)==0x90006000 && !mem.get(off+20) && mem.get(off+24)==n);
        assert(mem.get(off+28)==0x10c05 && mem.get(off+44)==0x1021);
        assert(!mem.get(off+32) && !mem.get(off+36) && !mem.get(off+40));
        for (unsigned j=0;j<41;++j) assert(!data[0x6000+j]);
        if (bells!=4) {
            assert(fault!=notHub);
            uint8_t config[41]={
                9,2,uint8_t(total),0,1,3,0,0xe0,50,
                9,4,0,0,1,9,0,uint8_t(usb3?3:fault==noTT?0:1),0,
                7,5,0x81,uint8_t(usb3?0x13:3),2,0,12,
                6,0x30,0,0,2,0};
            if (multi) {
                for (unsigned i=9;i<25;++i) config[i+16]=config[i];
                config[28]=1; config[32]=2;
                if (fault==badAlternate) config[28]=0;
            }
            if (fault==largeConfig) config[3]=255;
            if (fault==changedConfig && bells==6) config[5]=1;
            if (fault==badEndpoint) config[21]=2;
            if (fault==outEndpoint) config[20]=1;
            if (fault==badCompanion) config[29]=3;
            if (fault==invalidPower) config[8]=usb3?113:251;
            if (fault==zeroConfig) config[5]=0;
            if (fault==excessIface) config[4]=2;
            if (fault==changedBody && bells==6) reg(selected)|=1u<<17;
            for (unsigned j=0;j<n;++j) data[0x6000+j]=config[j];
            push(0x90000000+off+32-(fault==oldHeader && bells==6?48:0),0,
                 (fault==shortHeader?13u:1u)<<24,0x01018001);
            return;
        }
        mem.put(0x6000,usb3?0x03100112:0x02000112);
        mem.put(0x6004,usb3?0x09030009:0x40010009);
        data[0x6011]=1;
        if (multi || fault==noTT) data[0x6006]=multi?2:0;
        if (fault==notHub) data[0x6004]=8;
        if (fault==wrongProtocol) data[0x6006]=usb3?1:3;
        if (fault==wrongPacket) data[0x6007]=usb3?64:9;
        if (fault==badLength) data[0x6000]=8;
        if (fault==noConfig) data[0x6011]=0;
        push(fault==badPointer?0x90020000:0x90000000+off+32,0,((fault==shortData?13u:1u)<<24) |
             unsigned(fault==residual),0x01008001|((fault==wrongEp?2:1)<<16)|(fault==eventData?4:0));
    }
    bool store32(unsigned off,uint32_t v) {
        assert(lease && (cable || (off==op && !v)));
        assert(off!=companion && barriers);
        const bool drop=++nwrite==badWrite;
        if (off==op) {
            assert(v<=1);
            if (v) checkLayout();
            running=v!=0;
            reg(op+4)=v?(fault==stuckStart?1:0):(fault==stuckStop?0:1);
        } else if (off==selected) {
            assert(running && (v&512) && !(v&~0x2203f0u));
            if (v&16) {
                assert(!usb3 && !resets++ && elapsed>=100000 && !(v&0x220000));
                reg(selected)=fault==noReset?0x211:0x200203|((fault==wrongSpeed?1:3)<<10);
            } else if (v&0x20000) {
                if (fault!=lostCsc) reg(selected)&=~0x20000u;
            } else if (v&0x200000) {
                assert(!usb3);
                if (fault!=latePr) reg(selected)&=~0x200000u;
            } else assert(false);
            return !drop;
        } else if (off==db || off==db+4) {
            assert(running && ++bells<=(addressedBos?9u:7u));
            if (off==db) { assert(!v); commandEvent(); }
            else { assert(v==1); transferEvent(); }
            return !drop;
        } else {
            assert(off==op+0x38 || off==op+0x30 || off==op+0x34 || off==op+0x18 ||
                   off==op+0x1c || off==ir+8 || off==ir+16 || off==ir+20 || off==ir+24 || off==ir+28);
            if (off==ir+24 && running) { assert((v&8) && (v&~8u)==reg(off)+16); v&=~8u; }
            if (off==op+0x30 && fault==droppedStore) return true;
        }
        reg(off)=v;
        return !drop;
    }
    Report run() {
        Probe probe(*this,window,cfg,path,cc,usb3?Link::Usb3:Link::Usb2);
        const Report r=probe.run();
        const unsigned before=nread+nwrite;
        assert(!probe.run().touched && before==nread+nwrite);
        assert((!r.touched && !nwrite) || (r.halted && !running) || r.result==Result::Retain);
        if (r.result!=Result::Hub && r.result!=Result::OtherDevice) assert(!r.linkMbps);
        if (r.result!=Result::Hub) assert(!r.config.number && !r.config.maxMa && !r.config.endpoint);
        return r;
    }
};

// Drive the existing virtual xHC through the board's real notification,
// role and CC decoders. The independent fixture lease and stream are
// still required. No cached text is converted into a controller grant.
struct ObservedDock : Bus {
    nx_host_path::Evidence before{}, after{};
    nx_port_live::Status port{};
    bool changeAtDoorbell=false;
    ObservedDock(unsigned id,unsigned flip,unsigned mux) : Bus(ok,id) {
        before.pan={nx_alt::Subscription::Listening,nx_alt::Subscription::None,2,2,false};
        before.alt.listening=true;
        uint8_t notice[32]={12,128,0,0,2,0,0,0,0x16};
        notice[13]=uint8_t(flip);
        notice[14]=uint8_t(mux);
        if (mux!=1) {
            notice[10]=1; notice[11]=255;
            notice[20]=uint8_t(mux==2 ? 0x43 : 0x44);
        }
        assert(before.alt.observe(notice,sizeof notice,90));
        before.port={nx_ucsi::View::Ready,11,mux==1?0x402b0000u:0x406b0000u,0x110,0,96};
        after=before;
        port=nx_port_live::connectedSample([&](uint32_t *g,uint32_t *s) {
            *g=before.port.generation; *s=before.port.status; return true;
        },[&]() {
            return nx_port_live::withDirection([&](unsigned off) {return off?flip:1u;},[&]() {
                return nx_port_live::decode({2,0x5147,0x02ae,2,2,0x39,0xa9u|(flip<<1)});
            });
        },false);
        path=nx_qmp::Route::select(before.alt,before.pan,before.port,false,100);
        cc=port.contact();
        assert(cc.matches(path) && path.data==nx_qmp::Data::Host && !path.source);
    }
    bool current(const nx_qmp::Route &r,Link link) {
        if (!Bus::current(r,link)) return false;
        if (changeAtDoorbell && bells) after.alt.events=2;
        const auto now=100+elapsed/1000;
        // A USB2 diagnostic can outlive a lane grant. Revalidate the
        // original route separately even on the D+/D- companion port.
        if (!(nx_qmp::Route::select(after.alt,after.pan,after.port,after.pending,now)==r)) return false;
        const auto candidate=nx_host_path::assess(before,port,after,now);
        return link==Link::Usb2 ? candidate.usb2 : candidate.usb3;
    }
    Report check() {
        Probe p(*this,window,cfg,path,cc,usb3?Link::Usb3:Link::Usb2);
        return p.run();
    }
};

static void observedPaths() {
    for (unsigned id=3;id<=5;++id) for (unsigned flip=0;flip<2;++flip) {
        ObservedDock b(id,flip,1);
        b.before.alt={};
        b.before.alt.listening=true;
        b.before.pan.notices=b.before.pan.confirmed=0;
        b.after=b.before;
        const auto hs=nx_host_path::assess(b.before,b.port,b.after,100);
        assert(hs.usb2 && !hs.usb3);
        // Neither a previously selected route nor an empty new one can
        // turn this diagnostic into permission to access the controller.
        auto r=b.check();
        assert(r.result==Result::Refused && !r.touched && !b.nread && !b.nwrite);
        b.path=nx_qmp::Route::select(b.after.alt,b.after.pan,b.after.port,false,100);
        assert(!b.path.consistent() && !b.cc.matches(b.path));
        r=b.check();
        assert(r.result==Result::Refused && !r.touched && !b.nread && !b.nwrite);
    }
    for (unsigned flip=0;flip<2;++flip) for (unsigned mux=1;mux<=3;++mux)
    for (unsigned id=3;id<=5;++id) for (unsigned fault=0;fault<6;++fault) {
        ObservedDock b(id,flip,mux);
        if (fault==1) ++b.after.port.generation;
        if (fault==2) b.after.pan.waiting=true;
        if (fault==3) b.port.pin11^=1;
        if (fault==4) b.changeAtDoorbell=true;
        if (fault==5) b.lease=false;
        const auto r=b.check();
        if ((mux==2 && id!=3) || (fault && fault!=4)) {
            assert(r.result==Result::Refused && !r.touched && !b.nread && !b.nwrite);
        } else if (fault==4) {
            assert(r.result==Result::Changed && b.bells==1 && r.halted && !r.linkMbps);
        } else {
            assert(r.result==Result::Hub && r.halted && r.completions==7 &&
                   r.linkMbps==mbps(id) && r.config.selfPowered);
        }
    }
}

// Exercise the physical register adapter separately from the message
// decoder. Only the virtual xHC can be written and the Apps SMMU lock
// may never span a host access, port read or wait.
struct BoardDock : ObservedDock {
    bool lockedNow=false, allowMap=true, allowHost=true, allowPd=true, allowQmp=true;
    bool corruptOnStop=false, expired=false, retuned=false;
    unsigned samples=0, grants=0, maps=0, checks=0, coreReads=0;
    unsigned poison=0, lossAt=0;
    uint32_t flipBits=0;
    BoardDock(unsigned id,unsigned flip=0,unsigned mux=0) : ObservedDock(id,flip,mux?mux:1) {
        if (!mux) {
            before.alt={}; before.alt.listening=true;
            before.pan.notices=before.pan.confirmed=0;
            after=before;
        }
        port.repeater={"host",0x0b0e,0x80,0x80,0x40,0x40,nx_eusb2::mainline,true};
    }
    bool hostHeld(Window w,const Config &c,Reservation where) {
        return allowHost && where.slot==1 && where.bank==2 && Bus::owned(w,c);
    }
    bool lockStream() {
        assert(!lockedNow && !running);
        ++maps;
        lockedNow=allowMap;
        return lockedNow;
    }
    void unlockStream() { assert(lockedNow); lockedNow=false; }
    uint64_t nowMs() const { return 100+elapsed/1000+(expired && bells?1000:0); }
    bool evidence(nx_host_path::Evidence &out,uint64_t &stamp) {
        assert(!lockedNow && !running);
        out=samples++<2?before:after;
        stamp=nowMs();
        return true;
    }
    bool contact(nx_port_live::Status &out) {
        assert(!lockedNow && !running);
        out=port;
        if (retuned && bells) out.repeater.tune=nx_eusb2::vendor;
        return true;
    }
    bool pdSinkHeld(uint64_t generation,const nx_host_path::Evidence &e,const nx_qmp::Contact &c) {
        assert(!lockedNow && generation==1 && e.port.generation==11 && e.port.status==cc.status &&
               c.misc==cc.misc && c.status==cc.status && c.generation==cc.generation);
        if (++checks==lossAt) cable=false;
        return cable && allowPd;
    }
    bool qmpHeld(uint64_t generation,const nx_qmp::Route &r,Link link) {
        assert(!lockedNow && generation==1 && path==r && (link==Link::Usb3)==usb3);
        ++grants;
        return allowQmp;
    }
    bool readPhysical(uint64_t pa,uint32_t &v) {
        assert(!lockedNow && pa>=0x0a600000 && pa<0x0a700000);
        const unsigned off=unsigned(pa-0x0a600000);
        if (off<0x8000) return Bus::load32(off,v);
        assert(!running);
        ++coreReads;
        switch (off) {
        case 0xc120: v=0x33313130; break;
        case 0xc140: v=0x4020400a; break;
        case 0xc110: v=0x1000; break;
        case 0xc118: v=1; break;
        case 0xc2c0: assert(usb3); v=0; break;
        case 0xf8808: v=usb3?4:13; break;
        case 0xc200: case 0xf8810: case 0xf8830: v=0; break;
        default: assert(false); return false;
        }
        if (off==poison) v^=flipBits;
        return true;
    }
    bool writeHost(uint64_t pa,uint32_t word) {
        assert(!lockedNow && pa>=0x0a600000 && pa<0x0a608000);
        const bool done=Bus::store32(unsigned(pa-0x0a600000),word);
        if (corruptOnStop && bells && !running) at(cb+0x20)^=0x4000;
        return done;
    }
    Report runBoard(Wiring wiring=Wiring::Routed) {
        BoardHost h(*this,static_cast<WireIo &>(*this),stream,{1,2},window,cfg,
                    usb3?Link::Usb3:Link::Usb2,wiring);
        const Report result=h.run();
        const unsigned transactions=nread+nwrite+coreReads+maps;
        assert(h.run().result==Result::Refused && transactions==nread+nwrite+coreReads+maps);
        assert(!lockedNow && writes==15 && !result.configurationUnresolved);
        if (result.result!=Result::Hub) assert(!result.linkMbps && !result.config.number);
        return result;
    }
    void reject() {
        const Report r=runBoard();
        assert(r.result==Result::Refused && !r.touched && !nread && !nwrite && !bells);
    }
};

static void boardPaths() {
    // The same powered dock before and after unplugging HDMI. No PIPE
    // grant even though the DP assignment also advertises SuperSpeed.
    for (unsigned flip=0;flip<2;++flip) for (unsigned i=0;i<10;++i) {
        BoardDock b(i==6?4:3,flip,3);
        b.allowQmp=false;
        b.before.alt.hpd=0;
        switch (i) {
        case 1: b.before.alt.hpd=1; break;
        case 2: b.before.alt.irq=1; break;
        case 3: b.before.alt.pin=6; break;
        case 4: b.before.pan.confirmed=1; break;
        case 5: b.before.alt.received=b.before.port.sampled; break;
        case 7: b.before.alt.orientation^=1; break;
        case 8: b.before.port.status=b.port.ucsi=0x406b0800; break;
        case 9: b.before.alt.problem=nx_alt::Sample::Change; break;
        }
        b.after=b.before;
        const auto r=b.runBoard(Wiring::UtmiOnly);
        assert(!b.grants);
        if (!i)
            assert(r.result==Result::Hub && r.halted && r.linkMbps==480 && r.completions==7 &&
                   b.bells==7 && !r.details.ports && !b.running && b.coreReads==16);
        else assert(r.result==Result::Refused && !r.touched && !b.nread && !b.nwrite && !b.bells);
    }
    for (unsigned id=3;id<=5;++id) for (unsigned flip=0;flip<2;++flip)
    for (unsigned mux=0;mux<=3;++mux) {
        BoardDock b(id,flip,mux);
        if (id>3 && (!mux || mux==2)) { b.reject(); continue; }
        if (!mux) b.allowQmp=false;
        const auto r=b.runBoard();
        assert(r.result==Result::Hub && r.halted && r.completions==7 && r.linkMbps==mbps(id) &&
               r.config.number==3 && !r.details.ports && b.bells==7 && !b.active && !b.running);
        assert(b.samples==4 && b.maps==2 && b.coreReads==2*(id==3?(mux?7u:8u):9u) &&
               bool(b.grants)==bool(mux));
    }
    for (unsigned id=3;id<=5;++id) {
        const unsigned mux=id==3?0u:3u;
        for (unsigned i=0;i<22;++i) {
            BoardDock b(id,1,mux);
            switch (i) {
            case 0: b.allowPd=false; break;
            case 1: b.allowHost=false; break;
            case 2: b.allowMap=false; break;
            case 3: b.before.pending=true; break;
            case 4: b.before.pan.waiting=true; break;
            case 5: b.before.port.status=b.port.ucsi=0x402b5a44; break;
            case 6: b.before.port.status=b.port.ucsi=0x202b5a44; break;
            case 7: b.port.pin11^=1; break;
            case 8: b.port.repeater.ok=0; break;
            case 9: b.port.repeater.force=0; break;
            case 10: b.port.repeater.value=0; break;
            case 11: b.port.repeater.tuned=false; break;
            case 12: b.at(0x808)=0x803f0041; break;
            case 13: b.at(b.cb+0x20)^=0x4000; break;
            case 14: b.at(b.cb+0x30)^=1; break;
            case 15: tables[1024+28]^=4096; break;
            case 16: b.cfg.ttbr0^=UINT64_C(1)<<48; b.at(b.cb+0x24)^=1u<<16; break;
            case 17: b.elapsed=4100000; break;
            case 18: b.before.port.status=b.port.ucsi=0x202b0000; break;
            case 19: b.before.port.status=b.port.ucsi=0x40290000; break;
            case 20: b.port.repeater.kind=0x0b0d; break;
            case 21: b.port.repeater.enable=0; break;
            }
            b.reject();
        }
        const struct Invalid { unsigned reg; uint32_t mask; } invalid[]={
            {0xc120,1},{0xc140,1},{0xc110,0x3000},{0xc110,0x800},{0xc118,1},
            {0xc118,32},{0xc118,16},{0xc200,64},{0xc200,256},{0xc200,1u<<31},
            {0xf8808,1},{0xf8808,1u<<8},{0xf8810,1u<<20},{0xf8810,1u<<28},{0xf8830,1u<<24},
            {0xc2c0,1u<<17},{0xc2c0,1u<<31}
        };
        for (auto f:invalid) {
            if (id==3 && f.reg==0xc2c0) continue;
            BoardDock b(id,0,mux);
            b.poison=f.reg; b.flipBits=f.mask;
            b.reject();
        }
        {
            BoardDock b(id,0,1);
            b.allowQmp=false;
            b.reject();
        }
        for (unsigned i=0;i<8;++i) {
            BoardDock b(id,1,mux);
            if (i==0) b.fault=lostWire;
            if (i==1) b.fault=detach;
            if (i==2) ++b.after.port.generation;
            if (i==3) b.after.pending=true;
            if (i==4) b.expired=true;
            if (i==5) b.corruptOnStop=true;
            if (i==6) ++b.after.port.sampled;
            if (i==7) b.retuned=true;
            const auto r=b.runBoard();
            assert(r.touched && r.halted==(i!=0));
            assert(r.result==((i==0 || i==5)?Result::Retain:Result::Changed));
            assert(b.bells==((i<2 || i==4)?1u:7u));
        }
        // Loss of power or of the physical attachment can happen at
        // any boundary, including final validation after Disable Slot.
        BoardDock good(id,1,mux);
        assert(good.runBoard().result==Result::Hub);
        for (unsigned n=1;n<=good.checks;++n) {
            BoardDock b(id,1,mux); b.lossAt=n;
            const auto r=b.runBoard();
            assert(r.result!=Result::Hub && !r.linkMbps && (!r.touched || r.halted));
        }
    }
    BoardDock b(3);
    WireIo foreign;
    Stream<WireIo> fresh(b);
    assert(!b.stream.verifyMapped(foreign,{1,2},window,b.cfg));
    assert(!b.stream.verifyMapped(b,{1,3},window,b.cfg));
    assert(!fresh.verifyMapped(b,{1,2},window,b.cfg));
}

#include "nx729j_host_wire.h"

struct PrivateDock : BoardDock {
    HostDomain<HostWire> host;
    PrivateDock(unsigned id=3): BoardDock(id,1,id==3?0:3) { HostWire::reset(); }
    static bool held(void *p) { return !HostWire::denied && static_cast<PrivateDock *>(p)->lease; }
    static bool halted(void *p) { return HostWire::idle && !static_cast<PrivateDock *>(p)->running; }
    bool publish() { return host.prepare(1,this,held,halted); }
    bool hostHeld(Window w,const Config &c,Reservation s) { return host.owns(w,c,s); }
    bool lockStream() { return host.lockStream(); }
    void unlockStream() { host.unlockStream(); }
    bool page(const void *p,Page &out) { return host.page(p,out); }
    Report runPrivate() {
        const auto w=host.window();
        BoardHost h(*this,host,host.stream(),host.reservation(),w,host.config(),
                    usb3?Link::Usb3:Link::Usb2);
        const auto r=h.run();
        assert(!HostWire::locked && !HostWire::frees);
        return r;
    }
};

static void domains() {
    using M=HostWire;
    for (unsigned f=0;f<=8;++f) {
        PrivateDock b;
        auto &domain=b.host;
        assert(!domain.advance(&b,0,2) && b.publish());
        const auto old=domain.config();
        const auto w=domain.window();
        auto rs=domain.reservation();
        assert(!domain.advance(&b.host,1,3) && !domain.advance(&b,2,3) &&
               !domain.advance(&b,1,1) && !domain.advance(&b,1,0) &&
               !domain.advance(&b,1,UINT32_MAX) && !domain.advance(&b,1,uint64_t(1)<<32));
        if (f==1) b.running=true;
        if (f==2) M::idle=false;
        if (f==3) M::reg(0x804)^=1;
        if (f==4) M::reg(M::cb+0x58)|=1;
        if (f==5) tables[1024+9]^=0x1000;
        if (f==6) M::denied=true;
        if (f==7) M::busy=true;
        if (f==8) M::reg(M::cb+0x24)^=0x10000;
        assert(domain.advance(&b,1,3)==!f && !M::locked && !M::frees &&
               M::writes==16 && M::maps==1 && domain.retained());
        if (f) {assert(domain.config().generation==1);continue;}
        assert(!domain.owns(w,old,rs) && !domain.advance(&b,1,4));
        auto current=old;
        for (unsigned n=3;n<=129;n+=2) {
            current.generation=n;
            assert(domain.owns(w,current,rs) && domain.advance(&b,n,n+2));
        }
        assert(!M::locked && !M::frees && M::writes==16 && M::maps==1);
    }
    for (unsigned id=3;id<=5;++id) {
        PrivateDock b(id);
        M::tbi=id>3;
        assert(b.publish() && !b.publish() && b.host.ready() && b.host.retained());
        assert(M::writes==16 && M::locks==1 && M::waits==2 && M::maps==1);
        const auto &c=b.host.config();
        assert(c.cbar==0x1f302 && c.sid==0x40 && c.tcr==0x80a03020 && c.ttbr0>>48==2);
        const auto r=b.runPrivate();
        assert(r.result==Result::Hub && r.halted && r.completions==7 && r.linkMbps==mbps(id));
        assert(M::locks==3 && M::writes==16 && M::reg(0x804)==0x80000040);
    }
    for (unsigned fault=0;fault<7;++fault) {
        PrivateDock b;
        assert(!b.host.checkActive() && b.publish());
        M::idle=false;
        b.running=true;
        const auto writes=M::writes;
        if (fault==1) M::reg(0x804)^=1;
        if (fault==2) M::reg(M::cb+0x58)|=1;
        if (fault==3) M::reg(M::cb+0x24)^=0x10000;
        if (fault==4) M::denied=true;
        if (fault==5) M::busy=true;
        if (fault==6) tables[1024+31]^=4096;
        assert(b.host.checkActive()==!fault && !M::locked && M::writes==writes);
        assert(!b.host.lockStream()); // publication routines still require HCHalted
    }
    for (unsigned i=0;i<12;++i) {
        PrivateDock b;
        if (i==0) M::idle=false;
        if (i==1) M::unavailable=true;
        if (i==2) M::busy=true;
        if (i==3) M::reg(0x804)=0x80000040;
        if (i==4) M::reg(0x804)=0x803f0041;
        if (i==5) M::reg(0x20)^=1;
        if (i==6) M::changed=true;
        if (i==7) M::corrupt=true;
        if (i==8) M::badPage=true;
        if (i==9) for (unsigned j=1;j<61;++j) M::reg(0x80000+j*4096)=0x60;
        if (i==10) M::reg(0x1004)=0x30000;
        if (i==11) M::failLoad=301;
        assert(!b.publish() && !b.publish() && !b.host.retained() && !M::writes && !M::locked &&
               M::frees==unsigned(i!=0));
    }
    for (unsigned i=1;i<=18;++i) {
        PrivateDock b;
        if (i<=16) M::failStore=i;
        if (i==17) M::lose=true;
        if (i==18) M::timeout=true;
        assert(!b.publish() && !b.publish() && b.host.retained() && !b.host.ready());
        assert(M::writes==(i<=16?i:i==17?12u:13u) && !M::locked && !M::frees && !b.nread);
    }
    for (unsigned i=0;i<11;++i) {
        PrivateDock b;
        assert(b.publish());
        if (i==0) M::reg(0x1004)=0x1f302; // foreign VMID alias
        if (i==1) M::reg(0x81024)=0x20008; // foreign ASID alias
        if (i==2) M::reg(0x810)=0x803f0041;
        if (i==3) M::reg(M::cb+0x58)|=1;
        if (i==4) M::reg(0xc04)=1;
        if (i==5) M::reg(M::cb+0x10)=0x38061; // unsupported drift after publication
        if (i==6) M::reg(M::cb+0x20)^=0x4000;
        if (i==7) M::reg(M::cb+0x30)^=1;
        if (i==8) M::reg(0)^=1u<<16;
        if (i==9) tables[1024+31]^=0x1000;
        if (i==10) M::reg(0xc10)=3; // staged bank alias
        const auto r=b.runPrivate();
        assert(r.result==Result::Refused && !b.nread && !b.nwrite &&
               !b.host.ready() && b.host.retained() && b.host.status()==-24);
    }
}

static void faults(unsigned id) {
    const struct Case { Fault f; Result expected; } cases[]={
        {missingLease,Result::Refused}, {stale,Result::Refused}, {tablet,Result::Refused},
        {tablesDamaged,Result::Refused}, {notHalted,Result::Busy}, {stuckStart,Result::Timeout},
        {stuckStop,Result::Retain}, {overcurrent,Result::Overcurrent}, {unplugged,Result::Port},
        {noPower,Result::Port}, {wrongSpeed,Result::Speed}, {lostCsc,Result::Port},
        {lostWire,Result::Retain}, {detach,Result::Changed}, {otherOc,Result::Overcurrent},
        {changedPort,Result::Port}, {fatal,Result::Controller}, {oldCompletion,Result::Unexpected},
        {badSlot,Result::Unexpected}, {badPointer,Result::Unexpected}, {badHigh,Result::Unexpected},
        {failed,Result::Completion}, {timedOut,Result::Timeout}, {wrongEp,Result::Unexpected},
        {residual,Result::Unexpected}, {eventData,Result::Unexpected}, {shortData,Result::Completion},
        {wrongState,Result::Address}, {notHub,Result::OtherDevice}, {wrongProtocol,Result::Descriptor},
        {wrongPacket,Result::Descriptor}, {staleCycle,Result::Timeout}, {flood,Result::Unexpected},
        {badLength,Result::Descriptor}, {noConfig,Result::Descriptor}, {staleRing,Result::Busy},
        {badPort,Result::Unexpected}, {droppedStore,Result::Busy}, {crcrZero,Result::Hub},
        {shortHeader,Result::Completion}, {oldHeader,Result::Unexpected},
        {largeConfig,Result::Descriptor}, {changedConfig,Result::Descriptor},
        {badEndpoint,Result::Descriptor}, {outEndpoint,Result::Descriptor},
        {changedBody,Result::Port}, {invalidPower,Result::Descriptor}, {zeroConfig,Result::Descriptor},
        {excessIface,Result::Descriptor}
    };
    for (auto c:cases) {
        Bus b(c.f,id);
        const Report r=b.run();
        assert(r.result==c.expected);
        if (c.f==notHub) assert(b.bells==5 && r.completions==5 && !b.active);
        if (c.f==largeConfig) assert(b.bells==5 && r.step==Step::ConfigHeader);
        if (c.f==oldHeader) assert(b.bells==6 && r.step==Step::ConfigBody);
        if (c.f==lostWire || c.f==stuckStop) assert(!r.halted && r.touched);
    }
    if (id==3) {
        assert(Bus(noTT,id).run().result==Result::Hub);
        assert(Bus(multiTT,id).run().config.multiTt);
        assert(Bus(badAlternate,id).run().result==Result::Descriptor);
        assert(Bus(noReset,id).run().result==Result::Timeout);
        assert(Bus(latePr,id).run().result==Result::Port);
    } else {
        assert(Bus(badCompanion,id).run().result==Result::Descriptor);
        assert(Bus(notU0,id).run().result==Result::Port);
        assert(Bus(slowTrain,id).run().result==Result::Hub);
        assert(Bus(dropTraining,id).run().result==Result::Port);
    }
    {
        Bus b(ok,id);
        b.cfg.sctlr^=1;
        assert(b.run().result==Result::Refused && !b.nwrite && !b.nread);
    }
    Bus good(ok,id);
    assert(good.run().result==Result::Hub);
    {
        Bus b(ok,id);
        b.path.mode=nx_qmp::Mode::Dp4;
        assert(b.run().result==(id==3?Result::Hub:Result::Refused));
        if (id!=3) assert(!b.nwrite && !b.nread);
    }
    {
        Bus b(ok,id);
        b.path={nx_qmp::Mode::Usb3,nx_qmp::Data::Host,false,true,4,33,0x40390000};
        b.cc={33,0x40390000,0x69,0,8,0x20,true};
        assert(b.run().result==Result::Hub);
    }
    for (unsigned n=0;n<9;++n) {
        Bus b(ok,id);
        if (n==0) ++b.cc.generation;
        if (n==1) b.path.event=0;
        if (n==2) b.cc.misc^=2;
        if (n==3) b.path.source=true;
        if (n==4) b.cc.misc|=4;
        if (n==5) b.path.data=nx_qmp::Data::Device;
        if (n==6) b.cc.valid=false;
        if (n==7 || n==8) b.cc.status=b.path.status|=(1u<<(n==7?2:12));
        assert(b.run().result==Result::Refused && !b.nread && !b.nwrite);
    }
    for (unsigned i=1;i<=good.nread;++i) {
        Bus b(ok,id); b.badRead=i;
        assert(b.run().result!=Result::Hub);
    }
    for (unsigned i=1;i<=good.nwrite;++i) {
        Bus b(ok,id); b.badWrite=i;
        assert(b.run().result!=Result::Hub);
    }
    for (unsigned i=1;i<=good.calls;++i) {
        Bus b(ok,id); b.lostAt=i;
        const auto r=b.run();
        assert(r.result!=Result::Hub);
        if (b.nwrite && !r.halted) assert(r.result==Result::Retain);
    }
    for (unsigned i=1;i<=good.epochs;++i) {
        Bus b(ok,id); b.goneAt=i;
        const auto r=b.run();
        assert(r.result!=Result::Hub && (!b.nwrite || r.halted));
    }
}

static void geometry() {
    constexpr unsigned e=Bus::ext;
    const struct Bad { unsigned offset, word; } bad[]={
        {0,0x00960040}, {0,0x01000002}, {4,0x3010110}, {4,0x02000010}, {4,0x02000100},
        {8,26u<<27}, {8,1u<<21}, {16,0}, {16,0x1fff0000}, {16,0x4000000}, {16,0x2000000},
        {20,0x1001}, {20,0x7ffc}, {20,0x800}, {24,0x812}, {24,0x20}, {24,0xffffffe0},
        {e,0x2000102}, {e,0x2000002}, {e,1}, {e+4,0}, {e+8,0x102}, {e+8,0x100},
        {e+8,0x201}, {e+8,0x10000101}, {e+16,0x02000002}, {e+16,0x03211002},
        {e+24,0x20000101}, {e+24,0x20000103}, {e+32,0x000a4135}, {e+36,0x00050134},
        {e+36,0x000a4175}, {e+36,0x00144135}, {e+36,0x00058135}
    };
    for (auto x:bad) {
        Bus b;
        b.reg(x.offset)=x.word;
        const auto r=b.run();
        assert(!r.touched && !b.nwrite && r.result==Result::Geometry);
    }
    // Explicit and implicit speed tables. A USB 3.0 companion cannot
    // justify accepting a 10 Gb/s Port Speed ID on its own.
    for (unsigned n=0;n<4;++n) {
        Bus b(ok,5);
        b.reg(e+24)=0x102;
        b.reg(e+16)=0x03000002|((n==3?0x20:n==2?0x10:n)<<16);
        assert(b.run().result==(n?Result::Hub:Result::Speed));
    }
    for (unsigned id=3;id<=5;++id) {
        Bus b(ok,id);
        b.reg(e)=0x02000502;
        b.reg(e+8)=0x10000101;
        for (unsigned i=40;i>=20;i-=4) b.reg(e+i)=b.reg(e+i-4);
        b.reg(e+16)=0x01e00023;
        assert(b.run().result==Result::Hub);
    }
}

static void descriptors() {
    uint8_t h[9]={9,2,31,0,1,1,0,0x80,112};
    uint8_t body[31]={9,2,31,0,1,1,0,0x80,112, 9,4,0,0,1,9,0,3,0,
                      7,5,0x81,3,2,0,16, 6,0x30,0,0,2,0};
    HubConfig out{};
    assert(HubConfig::parse(h,body,sizeof body,4,3,out) && out.maxMa==896);
    for (unsigned n=0;n<=65535;++n) {
        h[2]=uint8_t(n); h[3]=uint8_t(n>>8);
        assert(HubConfig::size(h,4,3)==(n==31?31u:0u));
        assert(HubConfig::size(h,3,1)==(n==25?25u:0u));
        assert(HubConfig::size(h,3,2)==(n==41?41u:0u));
    }
    h[2]=31; h[3]=0;
    for (unsigned n=0;n<64;++n)
        assert(HubConfig::parse(h,body,n,5,3,out)==(n==31));
    assert(!HubConfig::parse(h,nullptr,31,4,3,out) && !out.number && !out.endpoint);
    for (unsigned i=0;i<9;++i) {
        body[i]^=1;
        assert(!HubConfig::parse(h,body,sizeof body,5,3,out));
        body[i]^=1;
    }
    for (unsigned addr=0;addr<256;++addr) {
        body[20]=uint8_t(addr);
        assert(HubConfig::parse(h,body,sizeof body,4,3,out)==(addr>=0x81 && addr<=0x8f));
    }
    body[20]=0x81;
    for (unsigned i=0;i<256;++i) {
        body[24]=uint8_t(i);
        assert(HubConfig::parse(h,body,sizeof body,4,3,out)==(i && i<=16));
        body[24]=16; body[29]=uint8_t(i);
        assert(HubConfig::parse(h,body,sizeof body,4,3,out)==(i && i<=2));
        body[29]=2;
    }
}

// A second, explicit fixture for an externally powered dock. Decode its
// requests independently of Area::query, including every transfer's tail.
enum class Defect {
    None, NoGrant, WrongId, Budget, VbusSource, BusPowered, AlreadySet, NoPower, LostPower,
    BadContext, BadConfig, Unplugged, WrongLength, WrongType, Changed, Capacity, BadStatus,
    BadPort, HubOcp, PortOcp, LocalLost, Dropped, OldStatus, BadDisable, BadRelease,
    Interval, Mult, MaxEsit, EsitHi, Burst, Cycle, FinalOcp, FinalPower, FinalConfig,
    BosSize, BosPrefix, BosSlow, BosLanes, BosCorrupt
};
struct Dock : Bus {
    unsigned ports, offset=0x5090, nextCmd=0x3030, classReads=0, snapshots=0, sets=0, releases=0;
    unsigned devConfig=0, portReads=0, denyAt=0, endpt;
    unsigned changePort=0, flip=0, bosReads=0;
    mutable unsigned checked=0;
    Defect defect;
    Dock(unsigned id,unsigned n,Defect f=Defect::None,unsigned stride=64,unsigned endpoint=1,unsigned ticket=1)
        : Bus(ok,id,false,stride,2,ticket),ports(n),endpt(endpoint),defect(f) {}
    static bool verify(const void *ctx,const nx_qmp::Route &path,Link kind,uint32_t identity,unsigned ma) {
        const Dock &b=*static_cast<const Dock *>(ctx);
        assert(b.lease && b.cable && b.path==path && !path.source && (kind==Link::Usb3)==b.usb3);
        assert(identity==0x55010042 && ma==(b.usb3?400u:100u));
        return ++b.checked!=b.denyAt;
    }
    void command() {
        const unsigned ctrl=mem.get(nextCmd+12);
        const unsigned type=(ctrl>>10)&63, id=endpt*2+1;
        const unsigned input=0x1000+stride, inputEp=input+stride*id, output=0x2000+id*stride;
        assert(!mem.get(nextCmd+4) && !mem.get(nextCmd+8) && ctrl>>24==1 && (ctrl&1));
        if (nextCmd==(afterSuper?0x3060u:0x3030u)) {
            assert(type==12 && !(ctrl&512) && !devConfig && checked && active && !sets);
            assert(mem.get(nextCmd)==0x90001000 && !mem.get(0x1000) &&
                   mem.get(0x1004)==(1u|(1u<<id)));
            assert(mem.get(input)==((id<<27)|(speed<<20)) && mem.get(input+4)==(root<<16));
            const unsigned packet=ports>15?4:2;
            assert(mem.get(inputEp)==(11u<<16) && mem.get(inputEp+4)==((packet<<16)|62u));
            assert(mem.get(inputEp+8)==0x90006401 && !mem.get(inputEp+12));
            const unsigned bytes=(defect==Defect::Capacity && usb3)?1:packet;
            assert(mem.get(inputEp+16)==(bytes|(bytes<<16)));
            assert(!mem.get(0x640c) && mem.get(0x65f0)==0x90006400 && mem.get(0x65fc)==0x1803);
            mem.put(0x2000,mem.get(input)); mem.put(0x200c,0x18000001);
            mem.put(output,mem.get(inputEp)|(defect==Defect::BadContext?0:1));
            mem.put(output+4,mem.get(inputEp+4)); mem.put(output+8,0x90006401);
            mem.put(output+16,mem.get(inputEp+16));
            if (defect==Defect::Interval) mem.put(output,mem.get(output)^(1u<<16));
            if (defect==Defect::Mult) mem.put(output,mem.get(output)|(1u<<8));
            if (defect==Defect::EsitHi) mem.put(output,mem.get(output)|(1u<<24));
            if (defect==Defect::MaxEsit) mem.put(output+16,bytes);
            if (defect==Defect::Burst) mem.put(output+4,mem.get(output+4)|(1u<<8));
            if (defect==Defect::Cycle) mem.put(output+8,0x90006400);
        } else if (nextCmd==0x3040) {
            assert(type==12 && (ctrl&512) && !mem.get(nextCmd) && !devConfig && releases==1);
            mem.put(0x200c,0x10000001);
            if (defect!=Defect::BadDisable) mem.put(output,0);
        } else {
            assert(nextCmd==0x3050 && type==10 && !mem.get(nextCmd) && !devConfig && releases==1);
            active=false;
        }
        push(0x90000000+nextCmd,0,1u<<24,0x01008401);
        nextCmd+=16;
    }
    void controlRead() {
        assert(checked && active);
        const unsigned req=mem.get(offset), hi=mem.get(offset+4), n=hi>>16, index=hi&65535;
        assert(mem.get(offset+8)==8 && mem.get(offset+12)==(n?0x30841u:0x841u));
        assert(!index || req==0xa3);
        const unsigned status=offset+(n?32:16);
        assert(!mem.get(status) && !mem.get(status+4) && !mem.get(status+8));
        assert(mem.get(status+12)==(n?0x1021u:0x11021u));
        if (n) {
            assert(mem.get(offset+16)==0x90006000 && !mem.get(offset+20) &&
                   mem.get(offset+24)==n && mem.get(offset+28)==0x10c05);
        }
        for (unsigned i=0;i<15;++i) assert(!data[0x6000+i]);
        switch (req) {
        case 0x0f000680: {
            assert(usb3 && !devConfig && nextCmd==0x3030 && !sets && bosReads<2);
            assert(n==(bosReads?50u:5u));
            for (unsigned i=0;i<256;++i) assert(!data[0x6000+i]);
            uint8_t wire[50]{};
            makeBos(wire);
            if (defect==Defect::BosSize) wire[3]=1;
            if (defect==Defect::BosPrefix && bosReads) wire[4]=4;
            if (defect==Defect::BosSlow) wire[44]=wire[48]=5;
            if (defect==Defect::BosLanes) wire[31]=0x22;
            if (defect==Defect::BosCorrupt) wire[46]=0x39;
            for (unsigned i=0;i<n;++i) data[0x6000+i]=wire[i];
            ++bosReads;
            break;
        }
        case 0x880:
            assert(n==1);
            assert(bosReads==(usb3?2u:0u));
            if (usb3 && !sets) for (unsigned i=0;i<256;++i) assert(!data[0x6000+i]);
            data[0x6000]=uint8_t(devConfig);
            if (defect==Defect::AlreadySet && !sets) data[0x6000]=1;
            if (defect==Defect::BadConfig && devConfig) data[0x6000]=2;
            if (defect==Defect::FinalConfig && snapshots==2) data[0x6000]=0;
            if (defect==Defect::BadRelease && releases) data[0x6000]=3;
            break;
        case 0x80:
            assert(n==2);
            data[0x6000]=(defect==Defect::NoPower || (devConfig && defect==Defect::LostPower))?0:1;
            if (defect==Defect::FinalPower && snapshots==2) data[0x6000]=0;
            break;
        case 0x30900:
            assert(!n && !devConfig && !sets++ && nextCmd==(afterSuper?0x3070u:0x3040u));
            devConfig=3;
            if (defect==Defect::Unplugged) cable=false;
            break;
        case 0x900:
            assert(!n && devConfig==3 && !releases++ && nextCmd==0x3040);
            devConfig=0;
            break;
        case 0x290006a0: case 0x2a0006a0: {
            const unsigned bytes=usb3?12:9+2*(ports/8);
            assert(devConfig==3 && (req==0x2a0006a0)==usb3 && n==(classReads?bytes:usb3?12:9));
            uint8_t hub[15]={uint8_t(bytes),uint8_t(usb3?0x2a:0x29),uint8_t(ports),
                             uint8_t(usb3?13:237),0,25,10,2,0,0,0,0};
            if (usb3) {hub[8]=0xff; hub[9]=0xff; hub[10]=2;}
            else for (unsigned i=8+ports/8;i<bytes;++i) hub[i]=255;
            if (defect==Defect::WrongLength) hub[0]++;
            if (defect==Defect::WrongType) hub[1]++;
            if (defect==Defect::Changed && classReads) hub[5]++;
            for (unsigned i=0;i<n;++i) data[0x6000+i]=hub[i];
            ++classReads;
            break;
        }
        case 0xa0:
            assert(devConfig==3 && classReads && n==4);
            ++snapshots;
            if (defect==Defect::HubOcp) mem.put(0x6000,2u<<16);
            if (defect==Defect::LocalLost && snapshots==2) mem.put(0x6000,1);
            if (defect==Defect::FinalOcp && snapshots==3) mem.put(0x6000,2);
            if (defect==Defect::BadStatus) mem.put(0x6000,4);
            break;
        case 0xa3:
            ++portReads;
            assert(devConfig==3 && n==4 && index && index<=ports);
            assert((snapshots==1 && index==portReads) ||
                   (snapshots==2 && index==2*ports+1-portReads));
            mem.put(0x6000,(usb3?0x200:0x100)|(index==1?3:index==ports?0x10000:0));
            if (snapshots==2 && changePort==index) mem.put(0x6000,mem.get(0x6000)^flip);
            if (defect==Defect::BadPort) mem.put(0x6000,2);
            if (defect==Defect::PortOcp && index==ports) mem.put(0x6000,8);
            break;
        default: assert(false); // no power, reset, clear-feature or arbitrary control transfer
        }
        const bool old=defect==Defect::OldStatus && devConfig;
        if (defect!=Defect::Dropped || !devConfig)
            push(0x90000000+status-(old?32:0),0,1u<<24,0x01018001);
        offset=status+16;
    }
    bool store32(unsigned off,uint32_t v) {
        if ((off!=db && off!=db+4) || bells<6) {
            const bool ok=Bus::store32(off,v);
            if (off==db+4) {
                if (bells==4) mem.put(0x6008,0x55010042);
                if (bells>4 && defect==Defect::BusPowered) data[0x6007]=0x80;
                if (bells==6) {
                    data[0x6014]=uint8_t(0x80|endpt);
                    if (ports>15) data[0x6016]=4;
                    if (defect==Defect::Capacity && usb3) data[0x601d]=1;
                }
            }
            return ok;
        }
        assert(lease && cable && running && barriers && active && ++bells<=96);
        ++nwrite;
        if (off==db) { assert(!v); command(); }
        else { assert(v==1); controlRead(); }
        return nwrite!=badWrite;
    }
    Report inspect() {
        HubGrant g{this,0x55010042,usb3?400u:100u,verify};
        if (defect==Defect::NoGrant) g.check=nullptr;
        if (defect==Defect::WrongId) g.identity^=1;
        if (defect==Defect::Budget) --g.maxMa;
        if (defect==Defect::VbusSource) path.source=true;
        Probe p(*this,window,cfg,path,cc,usb3?Link::Usb3:Link::Usb2);
        const Report r=p.runExternal(g);
        if (r.result!=Result::Hub) assert(!r.details.ports && !r.linkMbps && !r.config.number);
        if (r.touched && !r.halted) assert(r.result==Result::Retain);
        if (devConfig) assert(r.configurationUnresolved);
        return r;
    }
};

static void survey() {
    for (unsigned id=3;id<=5;++id) {
        const bool ss=id>3;
        const unsigned limit=ss?15:31;
        for (unsigned n=1;n<=limit;++n) {
            Dock b(id,n,Defect::None,n&1?32:64,1+(n-1)%15);
            const auto r=b.inspect();
            assert(r.result==Result::Hub && r.step==Step::Disable && r.halted && !r.configurationUnresolved);
            assert(b.snapshots==3 && b.portReads==2*n && b.sets==1 && b.releases==1 && !b.active);
            assert(b.offset<=0x5ff0 && b.mem.get(0x5ff0)==0x90005000 && b.mem.get(0x5ffc)==0x1803);
            assert(r.completions==b.bells && b.classReads==(!ss && n>7?2u:1u));
            assert(b.bosReads==(ss?2u:0u) && r.linkMbps==(ss?(id==4?5000u:10000u):480u));
            const auto &h=r.details;
            assert(h.ports==n && h.fixed==2 && h.powerGoodMs==50 && h.controllerMa==10 && h.compound);
            assert(h.power==HubDetails::Control::Individual && h.protection==HubDetails::Control::Individual);
            assert(h.indicators!=ss && h.ttBits==(ss?0:32) && h.headerNs==(ss?200:0) &&
                   h.pathNs==(ss?65535:0));
            assert(h.powered==(2u<<n)-2 && h.enabled==2 && h.connected==2 && h.changed==(n>1?1u<<n:0));
        }
        const Defect faults1[]={Defect::NoGrant,Defect::WrongId,Defect::Budget,Defect::VbusSource,
                       Defect::BusPowered,Defect::AlreadySet,Defect::NoPower,Defect::BadContext,
                       Defect::Interval,Defect::Mult,Defect::MaxEsit,Defect::EsitHi,Defect::Burst,Defect::Cycle};
        for (auto f : faults1) {
            Dock b(id,8,f);
            const Report r=b.inspect();
            assert(r.result!=Result::Hub && !b.sets && !b.releases && !r.configurationUnresolved);
            if (f==Defect::NoGrant || f==Defect::VbusSource) assert(!b.nwrite && !b.nread);
        }
        if (ss) {
            const Defect failures[]={Defect::BosSize,Defect::BosPrefix,Defect::BosCorrupt,
                                     Defect::BosSlow,Defect::BosLanes};
            for (auto f : failures) {
                Dock b(id,8,f);
                const Report r=b.inspect();
                if (id==4 && (f==Defect::BosSlow || f==Defect::BosLanes)) {
                    assert(r.result==Result::Hub && r.linkMbps==5000);
                    continue;
                }
                assert(r.result==Result::Capability && r.halted && !b.sets && !b.releases &&
                       !r.configurationUnresolved && b.bosReads==(f==Defect::BosSize?1u:2u));
            }
        }
        const Defect faults2[]={Defect::WrongLength,Defect::WrongType,Defect::BadStatus,Defect::BadPort,
                       Defect::BadDisable,ss?Defect::Capacity:Defect::Changed};
        for (auto f : faults2) {
            Dock b(id,8,f);
            const Report r=b.inspect();
            assert(r.result==(f==Defect::BadDisable?Result::Configuration:Result::Class));
            assert(b.sets==1 && b.releases==1 && !r.configurationUnresolved);
        }
        const Defect faults3[]={Defect::LostPower,Defect::BadConfig,Defect::Unplugged,Defect::HubOcp,
                       Defect::PortOcp,Defect::LocalLost,Defect::OldStatus,Defect::Dropped,Defect::BadRelease,
                       Defect::FinalOcp,Defect::FinalPower,Defect::FinalConfig};
        for (auto f : faults3) {
            Dock b(id,8,f);
            const Report r=b.inspect();
            assert(r.result!=Result::Hub && r.configurationUnresolved && b.sets==1 &&
                   b.releases==unsigned(f==Defect::BadRelease));
            if (f==Defect::HubOcp || f==Defect::PortOcp) assert(r.result==Result::Overcurrent);
            if (f==Defect::Dropped) assert(r.result==Result::Timeout);
            if (f==Defect::OldStatus) assert(r.result==Result::Unexpected);
        }
        // Every socket, including port 31. A stale latched connection
        // change on the last port is OK only if both reads agree.
        for (unsigned p=1;p<=limit;++p) {
            const unsigned mutations[]={p==1?3u:1u,ss?512u:256u,ss?96u:4u,16u,1u<<16,
                                        ss?1u<<22:1u<<18,8u,8u<<16,0x8000u};
            for (auto mask : mutations) {
                Dock b(id,limit); b.changePort=p; b.flip=mask;
                const auto r=b.inspect();
                const bool oc=mask==8 || mask==(8u<<16);
                assert(r.result==(oc?Result::Overcurrent:mask==0x8000?Result::Class:Result::PortChanged));
                assert(r.step==Step::PortStatus && r.halted && r.configurationUnresolved==oc);
                assert(b.portReads==2*limit+1-p && b.sets==1 && b.releases==unsigned(!oc));
            }
        }
        const Defect finalFaults[]={Defect::FinalPower,Defect::FinalConfig,Defect::FinalOcp};
        for (auto f : finalFaults) {
            Dock b(id,8,f); b.changePort=8; b.flip=1;
            const auto r=b.inspect();
            assert(r.result==(f==Defect::FinalPower?Result::Power:
                              f==Defect::FinalOcp?Result::Overcurrent:Result::Configuration));
            assert(r.configurationUnresolved && !b.releases && b.portReads==9);
        }
        Dock good(id,8);
        assert(good.inspect().result==Result::Hub);
        for (unsigned n=1;n<=good.checked;++n) {
            Dock b(id,8); b.denyAt=n;
            const Report r=b.inspect();
            assert(r.result!=Result::Hub && b.checked==n && r.halted);
        }
        for (unsigned n=1;n<=good.nwrite;++n) {
            Dock b(id,8); b.badWrite=n;
            assert(b.inspect().result!=Result::Hub);
        }
    }
    HubConfig cfg{};
    cfg.number=1; cfg.packet=4; cfg.payload=4; cfg.protocol=1;
    uint8_t desc[15]={15,0x29,31,0,0,255,0,0,0,0,128,255,255,255,255};
    HubDetails out{};
    for (unsigned ports=0;ports<=255;++ports) {
        desc[2]=uint8_t(ports);
        for (unsigned bytes=0;bytes<=15;++bytes) {
            desc[0]=uint8_t(bytes);
            assert(HubDetails::parse(desc,bytes,3,cfg,out)==
                   (ports && ports<=31 && bytes==9+2*(ports/8)));
        }
    }
    desc[2]=31;
    assert(HubDetails::parse(desc,sizeof desc,3,cfg,out) && out.fixed==(1u<<31));
    assert(out.port(31,3,0x10103)==HubDetails::State::Ok && out.powered==(1u<<31));
    assert(out.port(31,3,0)==HubDetails::State::Ok && !out.powered && !out.enabled &&
           !out.connected && !out.changed && out.fixed==(1u<<31));
    assert(out.port(31,3,0x10103)==HubDetails::State::Ok);
    assert(out.port(31,3,8)==HubDetails::State::Fault && !out.powered && !out.connected &&
           !out.enabled && !out.changed);
    assert(out.port(32,3,0)==HubDetails::State::Invalid);
    assert(out.port(1,3,8u<<16)==HubDetails::State::Fault);
    assert(out.port(3,5,0x100)==HubDetails::State::Ok && !(out.powered&8));
    assert(!HubDetails::parse(nullptr,15,3,cfg,out) && !out.ports);
    assert(!HubDetails::parse(nullptr,0,3,cfg,out));
    Area a{data};
    unsigned off=Area::setup(3);
    assert(!a.query(off,Area::Query::Release,3,0,3));
    assert(!a.query(off,Area::Query::Enable,0,0,4));
    assert(!a.query(off,Area::Query::Port,16,4,4));
    assert(!a.query(off,Area::Query::Status,0,1,3));
    assert(!a.query(off,Area::Query::Hub,0,15,5));
    assert(!a.query(off,Area::Query::Hub,0,16,3));
    assert(!a.query(off,Area::Query::Bos,0,5,3));
    assert(!a.query(off,Area::Query::Bos,1,5,4));
    assert(!a.query(off,Area::Query::Bos,0,14,5));
    assert(!a.query(off,Area::Query::Bos,0,257,5));
    assert(!a.query(off,Area::Query::Active,0,4,5));
    assert(!a.query(off,Area::Query::Power,0,2,6));
    assert(!a.query(off,static_cast<Area::Query>(99),0,1,3));
    assert(off==Area::setup(3));
    off=0xfffffff0;
    assert(!a.query(off,Area::Query::Hub,0,12,5));
}

static void capabilities() {
    uint8_t data[257]{},h[5]{};
    auto parse=[&](unsigned n,unsigned speed=5) {
        for (unsigned i=0;i<5;++i) h[i]=data[i];
        return HubBos::parse(h,data,n,speed);
    };
    makeBos(data);
    assert(parse(50) && parse(50,4) && !parse(50,3));
    assert(!HubBos::parse(h,nullptr,50,5));
    for (unsigned i=0;i<=257;++i) {
        assert(parse(i)==(i==50));
        data[2]=uint8_t(i); data[3]=uint8_t(i>>8);
        assert(parse(i)==(i==50));
        makeBos(data);
    }
    for (unsigned offset=0;offset<=46;offset++) {
        if (offset!=4 && offset!=5 && offset!=12 && offset!=22 && offset!=26 &&
            offset!=27 && offset!=30 && offset!=31) continue;
        for (unsigned value=0;value<256;++value) {
            makeBos(data);
            const auto original=data[offset];
            data[offset]=uint8_t(value);
            assert(parse(50)==(value==original || (offset==30 && value==9)));
        }
    }
    // Every local ID is independent of the reported PORTSC speed ID.
    for (unsigned id=0;id<16;++id) {
        makeBos(data);
        data[42]=uint8_t(0x30|id); data[46]=uint8_t(0xb0|id);
        assert(parse(50)==(id!=4));
    }
    makeBos(data);
    data[42]=0x29; data[46]=0xa9;
    data[44]=data[48]=0x10; data[45]=data[49]=0x27;
    assert(parse(50)); // 10,000 Mbit/s
    data[49]=0;
    assert(!parse(50));
    makeBos(data);
    data[2]=22; data[4]=2;
    assert(parse(22,4) && !parse(22,5));
    // Do not require or interpret a platform UUID, container ID, or
    // vendor-specific records. Skip only strictly bounded records.
    makeBos(data);
    data[2]=0; data[3]=1; data[4]=5;
    data[50]=20; data[51]=16; data[52]=4;
    data[70]=186; data[71]=16; data[72]=0xfe;
    assert(parse(256));
    data[70]++;
    assert(!parse(256));
    data[70]--; data[52]=3;
    assert(!parse(256));
    makeBos(data);
    const unsigned corrupt[]={0,1,6,13,16,18,23,25,28,29,32,33,38,39,40,43,46,48};
    for (auto i : corrupt) {
        makeBos(data); data[i]=0xff;
        assert(!parse(50));
    }
}

int main() {
    domains();
    boardPaths();
    observedPaths();
    capabilities();
    survey();
    descriptors();
    for (unsigned id=3;id<=5;++id) {
        for (unsigned j=0;j<4;++j) for (unsigned n=0;n<=25;++n) {
            Bus b(ok,id,j&1,j&2?32:64,n);
            const auto r=b.run();
            assert(r.result==Result::Hub && r.step==Step::Disable && r.halted);
            assert(r.completions==7 && b.bells==7 && !b.active && b.resets==unsigned(id==3));
            assert(r.config.number==3 && r.config.protocol==(id==3?1u:3u) && !r.config.multiTt &&
                   r.config.endpoint==0x81 && r.config.packet==2 && r.config.interval==12 &&
                   r.config.selfPowered && r.config.remoteWake && r.config.maxMa==(id==3?100u:400u));
            assert(r.linkMbps==(id==3?480u:id==4?5000u:10000u));
        }
        faults(id);
    }
    geometry();
}
