// SPDX-License-Identifier: BSD-2-Clause-Patent
// Independent xHC, transaction translator and boot HID devices. Only writes
// to the controller's doorbells can cause simulated command completions.
#include "NxHidTransfer.h"
#include "nx729j_hub_hid_fixture.h"

enum class Fault { None, OldCommand, OldControl, EventSlot, EventHigh, EventData,
                   ShortControl, OldInterrupt, EventEndpoint, Revoked,
                   Stall, Silent, PortOverCurrent, Detached, Power, DirtySlot, LostPacket };
struct Model {
    static constexpr unsigned op=0x40, db=0x1000, ir=0x820;
    static constexpr unsigned port1=op+0x400;
    static constexpr uint64_t generation=123;
    uint64_t currentGeneration=generation;
    static constexpr unsigned childArea(unsigned slot) { return 0x18000+0x2000*(slot-2); }
    static constexpr unsigned map(unsigned slot) { return slot==1 ? outCtx : childArea(slot); }
    struct Ring {
        unsigned base=0,count=0,position=0,wraps=0;
        bool cycle=true;
        void init(unsigned off,unsigned n,unsigned pos=0) {
            base=off;count=n;position=pos;wraps=0;cycle=true;
        }
        unsigned take(Area m) {
            assert(count && position<count);
            unsigned off=base+16*position;
            if (position==count-1) {
                assert(m.get(off)==iova(base) && !m.get(off+4));
                assert((m.get(off+12)&0xfc03)==((6u<<10)|2|unsigned(cycle)));
                ++wraps;position=0;cycle=!cycle;off=base;
            }
            assert((m.get(off+12)&1)==unsigned(cycle));
            ++position;
            return off;
        }
    };
    struct Pending { unsigned trb=0,pointer=0,bytes=0; };
    struct Slot {
        bool enabled=false;
        unsigned port=0;
        Ring ep0{},in[2]{},led{};
        unsigned indicator=0;
        unsigned dci[2]{};
        Pending pending[2]{};
    };
    uint8_t data[nx_usb::dma::kBytes]{};
    uint32_t regs[aperture/4]{};
    Area mem{data};
    Caps caps{};
    Ring command{};
    Slot slot[6]{};
    unsigned inserted[24]{},changes[24]{};
    Child device[24]{};
    // 1..7 are first tier sockets, 9..23 are behind the extra hub.
    unsigned bridge=0,downPorts=0,downSelected=0,downSupply=1,downFlags=0,downMa=30;
    unsigned downGood=5,downTt=24,parkedHubs=0,markedDown=0,bridgeSlot=0;
    bool shortHub=false,badChildAddress=false,badTranslator=false;
    bool native=false,boardNative=false,stopLate=false,noStop=false;
    Ring statusIn{},branchIn{};
    unsigned branchPending=0,branchEvents=0,branchStops=0,idleRates[6]{},idleOps=0;
    bool keepBranchCursor=false,lateBranch=false;
    void branchEvent(unsigned mask,unsigned bytes=2,unsigned code=0) {
        assert(native && bridgeSlot && branchPending && bytes && bytes<=2);
        mem.put(map(bridgeSlot)+0x1800,mask);
        event(branchPending,bridgeSlot,7,code?code:(bytes==2?1:13),2-bytes);
        branchPending=0;
    }
    unsigned statusPending=0,indications=0,acks=0;
    void nativeMode() {
        native=true;
        statusIn.init(parked,parkedSize);
        for (unsigned j=1;j<=nports;++j) inserted[j]=0x100;
    }
    void statusEvent(unsigned mask,unsigned bytes=1) {
        assert(native && statusPending && bytes && bytes<=2);
        mem.put(buffer+0x800,mask);
        event(statusPending,1,3,bytes==2?1:13,2-bytes);
        statusPending=0;
    }
    unsigned torn[6]{},ntorn=0;
    uint32_t enabledOutlets=0,restoredOutlets=0;
    unsigned latchFault=0;
    unsigned failDisable=0,failDuringStatus=0,flipAfterStatus=0;
    void transaction(unsigned id,unsigned which=0,unsigned residual=0) {
        assert(id>1 && id<=5 && which<=1);
        auto &s=slot[id];auto &p=s.pending[which];
        assert(p.trb && s.enabled && s.dci[which]>1 && p.bytes>=residual);
        event(p.trb,id,s.dci[which],4,residual);
        p={};
    }
    unsigned controlLights=0,interruptLights=0,lastMask=0;
    bool badLightLayout=false,badOUT=false;
    void keyboardLights(unsigned at,unsigned target=3) {
        auto &d=device[at];
        assert(d.cfg[2]==34 && d.cfg[4]==1 && d.cfg[16]==1 && d.endpoints[0]==0x81);
        const uint8_t out[]={7,5,uint8_t(target),3,1,0,6};
        d.cfg[13]=2;d.cfg[2]+=7;
        memcpy(d.cfg+34,out,7);
    }
    void secondHub(unsigned at,unsigned count,bool multi=false) {
        assert(at && at<=nports && count && count<=15);
        bridge=at;downPorts=count;downSelected=0;
        inserted[at]=0x101;changes[at]=1;
        auto &d=device[at];d={};d.speed=High;d.mps=64;
        const uint8_t cfg[]={
            9,2,uint8_t(multi?41:25),0,1,4,0,0xc0,15,
            9,4,0,0,1,9,0,1,0,7,5,0x83,3,2,0,12,
            9,4,0,1,1,9,0,2,0,7,5,0x83,3,2,0,12
        };
        memcpy(d.cfg,cfg,sizeof cfg);
        for (unsigned j=1;j<=count;++j) {
            inserted[8+j]=0x100;
            changes[8+j]=0;
        }
    }
    unsigned nports=2,produced=0,consumed=0,delay=0,writes=0,fences=0,interrupts=0;
    unsigned closes=0,configs=0,resets=0,markedHub=0,evaluates=0,assigned=0,ma=0;
    unsigned limit=500,deviceStatus=1,selection=1,hubStatus=0,erdpFence=0,ttBits=8;
    bool held=true;
    Fault fault=Fault::None;
    Model(unsigned stride=64,unsigned c=0,unsigned e=0,unsigned t=0) {
        caps.op=op;caps.runtime=0x800;caps.door=db;caps.ports=2;
        caps.usb2=1;caps.usb3=2;caps.stride=stride;caps.pads=2;caps.hsSlot=3;
        mem.init(caps);
        reg(0)=0x01100040;reg(4)=0x02000110;reg(8)=2u<<27;reg(16)=stride==64?4:0;
        reg(20)=db;reg(24)=0x800;reg(op)=1;reg(op+8)=1;
        reg(op+0x18)=iova(commands)|1;reg(op+0x30)=iova(dcbaa);reg(op+0x38)=5;
        reg(port1)=0xe03;reg(port1+16)=0x200;
        reg(ir+8)=1;reg(ir+16)=iova(erst);reg(ir+24)=iova(events+16*e);
        command.init(commands,256,c);produced=consumed=e;
        // The root-hub probe left these events consumed, with cycle bit 1.
        for (unsigned n=0;n<e;++n) mem.trb(events+16*n,0,0,1u<<24,(33u<<10)|1u);
        slot[1].enabled=true;slot[1].ep0.init(control,256,t);
        mem.put(outCtx,(3u<<27)|(3u<<20));mem.put(outCtx+4,1u<<16);
        mem.put(outCtx+12,(3u<<27)|1);
        mem.put(outCtx+stride,1);mem.put(outCtx+stride+4,(64u<<16)|(4u<<3)|6);
        mem.put(outCtx+stride+8,iova(control+16*t)|1);mem.put(outCtx+stride+16,8);
        mem.put(outCtx+3*stride,(11u<<16)|1);mem.put(outCtx+3*stride+4,(2u<<16)|(7u<<3)|6);
        mem.put(outCtx+3*stride+8,iova(parked)|1);mem.put(outCtx+3*stride+16,(2u<<16)|2);
        mem.trb(parked+16*(parkedSize-1),iova(parked),0,0,(6u<<10)|3);
    }
    uint32_t &reg(unsigned off) { assert(!(off&3) && off<aperture);return regs[off/4]; }
    bool live(uint64_t g) const { return held && g==currentGeneration; }
    bool power(unsigned total) { ma=total;return total<=limit && (fault!=Fault::Power || !total); }
    void delayUs(unsigned us) { assert(us && us<=10000);delay+=us;assert(delay<3000000); }
    void fence() { ++fences; }
    bool load32(unsigned off,uint32_t &v) {
        assert(held);
        v=reg(off);
        if (off==port1 && fault==Fault::PortOverCurrent) v|=8;
        if (off==port1 && fault==Fault::Detached) v&=~1u;
        return true;
    }
    void attach(unsigned id,unsigned protocol,unsigned speed=Low) {
        assert((id>0 && id<=nports) || (id>8 && id<=8+downPorts));
        inserted[id]=0x101;changes[id]=1;
        device[id]={};device[id].init(protocol,speed);
    }
    void unplug(unsigned id) { inserted[id]=0x100;changes[id]=1; }
    void event(unsigned off,unsigned id,unsigned ep,unsigned code=1,unsigned residual=0) {
        if (fault==Fault::Silent) return;
        if (fault==Fault::Revoked) { held=false; return; }
        assert(produced-consumed<255);
        unsigned kind=ep?32u:33u;
        if ((fault==Fault::OldControl && ep==1) || (fault==Fault::OldInterrupt && ep>1) ||
            (fault==Fault::OldCommand && !ep)) off-=16;
        if (fault==Fault::ShortControl && ep==1) {code=13;residual=1;}
        if (fault==Fault::Stall) code=6;
        if (fault==Fault::EventSlot) id++;
        if (fault==Fault::EventEndpoint && ep>1) ep+=2;
        const unsigned bit=1-((produced/256)&1);
        const unsigned at=events+16*(produced%256);
        mem.trb(at,iova(off),fault==Fault::EventHigh?1:0,(code<<24)|residual,
                (id<<24)|(ep<<16)|(kind<<10)|bit|(fault==Fault::EventData?4:0));
        ++produced;
    }
    void copy(unsigned dst,unsigned src) {
        for (unsigned i=0;i<caps.stride;i+=4) mem.put(dst+i,mem.get(src+i));
    }
    void execute() {
        const unsigned off=command.take(mem),ctrl=mem.get(off+12);
        const unsigned type=(ctrl>>10)&63, stride=caps.stride;
        unsigned id=ctrl>>24;
        assert(!mem.get(off+4) && !mem.get(off+8));
        if (type==9) {
            assert(!id && ((ctrl>>16)&31)==caps.hsSlot);
            for (unsigned i=2;i<=5;++i) if (!slot[i].enabled) { id=i;break; }
            assert(id);slot[id]={};slot[id].enabled=true;
            if (fault==Fault::DirtySlot) mem.put(dcbaa+8*id,iova(map(id)));
        } else {
            assert(id && id<=5 && slot[id].enabled);
            auto &s=slot[id];
            const unsigned dst=map(id),in=inCtx+stride;
            if (type==15) {
                assert(native && id==1 && ((ctrl>>16)&31)==3 && !mem.get(off));
                if (stopLate && statusPending) statusEvent(2);
                if (statusPending) event(statusPending,1,3,26,2);
                statusPending=0;
                if (!noStop) mem.put(outCtx+3*stride,3);
            } else if (type==10) {
                assert((id>1 || (native && !selection && !statusPending)) && !mem.get(off));
                if (failDisable==id) { transaction(id);failDisable=0; }
                if (s.port==bridge && bridge) {
                    for (unsigned j=2;j<=5;++j) assert(!slot[j].enabled || slot[j].port<=8);
                    if (branchPending) {
                        assert(native && id==bridgeSlot);
                        if (lateBranch) branchEvent(2);
                        else event(branchPending,id,7,26,2);
                        branchPending=0;++branchStops;
                    }
                    bridgeSlot=downSelected=0;
                }
                if (ntorn<6) torn[ntorn++]=s.port;
                if (s.port) device[s.port].slot=0;
                s={};++closes;
            } else {
                assert(mem.get(off)==iova(inCtx) && mem.get(dcbaa+8*id)==iova(dst));
                assert(!mem.get(dcbaa+8*id+4));
                unsigned adds=mem.get(inCtx+4);
                if (type==11) {
                    assert(!(ctrl&(1u<<9)) && adds==3 && id>1 && markedHub==1);
                    const unsigned route=mem.get(in)&0xfffff;
                    const bool nested=route>15;
                    const unsigned local=nested?route>>4:route;
                    if (nested) assert(bridge && (route&15)==bridge && markedDown && bridgeSlot &&
                                      local<=downPorts && downSelected==4);
                    else assert(route && route<=nports);
                    const auto physical=nested?8+local:local;
                    assert(inserted[physical]&2);
                    auto &child=device[physical];
                    const unsigned rate=child.speed;
                    assert(((mem.get(in)>>20)&15)==rate && mem.get(in+4)==(1u<<16));
                    if (rate!=High) assert(mem.get(in+8)==((nested?bridgeSlot:1)|(local<<8)));
                    else assert(!mem.get(in+8));
                    assert(!child.slot);child.slot=id;s.port=physical;
                    const unsigned ep0=in+stride;
                    assert((mem.get(ep0+4)>>16)==(rate==High?64u:8u));
                    assert((mem.get(ep0+4)&63)==38 && !mem.get(ep0+12));
                    assert(mem.get(ep0+8)==(iova(dst+0x1000)|1));
                    s.ep0.init(dst+0x1000,32);
                    copy(dst,in);mem.put(dst+12,(2u<<27)|id);
                    copy(dst+stride,ep0);mem.put(dst+stride,1);++assigned;
                    if (nested && badChildAddress) mem.put(dst+8,1|(local<<8));
                } else if (type==13) {
                    assert(id>1 && adds==2);
                    const auto bytes=mem.get(in+stride+4)&0xffff0000;
                    assert((bytes>>16)==device[s.port].mps);
                    if (fault!=Fault::LostPacket)
                        mem.put(dst+stride+4,bytes|(mem.get(dst+stride+4)&65535));
                    ++evaluates;
                } else {
                    assert(type==12 && (adds&1));
                    if (id==1) {
                        assert(adds==1 && (mem.get(in)&(1u<<26)) && !(mem.get(in)&(1u<<25)));
                        assert((mem.get(in+4)>>24)==nports);
                        assert(((mem.get(in+8)>>16)&3)==ttBits/8-1);
                        ++markedHub;
                    } else if (s.port==bridge && bridge) {
                        assert((mem.get(in)&0xfffff)==bridge);
                        if (adds==1) {
                            assert(parkedHubs && downSelected && id==bridgeSlot);
                            assert(mem.get(in)==((7u<<27)|(1u<<26)|(3u<<20)|bridge));
                            assert(mem.get(in+4)==((1u<<16)|(downPorts<<24)));
                            assert(mem.get(in+8)==((downTt/8-1)<<16));
                            ++markedDown;
                        } else {
                            assert(adds==129 && !downSelected && !bridgeSlot);
                            const auto ep=in+7*stride,actual=dst+7*stride;
                            assert(mem.get(ep)==(11u<<16) && mem.get(ep+4)==((2u<<16)|62));
                            assert(mem.get(ep+8)==(iova(dst+0x1200)|1));
                            assert(mem.get(dst+0x1200+31*16)==iova(dst+0x1200));
                            assert(mem.get(dst+0x1200+31*16+12)==((6u<<10)|3));
                            copy(actual,ep);mem.put(actual,mem.get(actual)|1);
                            bridgeSlot=id; ++parkedHubs;
                            if (native) branchIn.init(dst+0x1200,32);
                        }
                    } else {
                        auto &child=device[s.port];
                        unsigned found=0;
                        for (unsigned dci=2;dci<32;++dci) if (adds&(1u<<dci)) {
                            if (!(dci&1)) {
                                assert(native && !s.indicator && child.cfg[13]==2 && dci==2u*child.cfg[36]);
                                const auto ep=in+dci*stride,actual=dst+dci*stride;
                                const unsigned interval=5;
                                assert(mem.get(ep)==(interval<<16) && mem.get(ep+4)==((1u<<16)|(3u<<3)|6));
                                assert(mem.get(ep+8)==(iova(dst+0x1c00)|1u) && !mem.get(ep+12));
                                assert(mem.get(ep+16)==0x10001);
                                assert(mem.get(dst+0x1c00+31*16)==iova(dst+0x1c00));
                                assert(mem.get(dst+0x1c00+31*16+12)==((6u<<10)|3u));
                                copy(actual,ep);
                                mem.put(actual,(interval<<16)|1);
                                if (badOUT) mem.put(actual+8,iova(dst+0x1200)|1u);
                                s.indicator=dci;s.led.init(dst+0x1c00,32);
                                continue;
                            }
                            assert(found<2);
                            const auto ep=in+dci*stride,actual=dst+dci*stride;
                            const auto ring=mem.get(ep+8);
                            assert(!mem.get(ep+12) && (ring&1));
                            assert((mem.get(ep+4)&0xffff0038)==((8u<<16)|(7u<<3)));
                            assert((mem.get(ep+16)>>16)==8);
                            unsigned pipe=0;
                            while (pipe<child.bootCount && 2*(child.endpoints[pipe]&15)+1!=dci) ++pipe;
                            assert(pipe<child.bootCount && !s.dci[pipe]);
                            assert(ring==(iova(dst+0x1200+0x200*pipe)|1));
                            s.in[pipe].init(dst+0x1200+0x200*pipe,32);s.dci[pipe]=dci;
                            copy(actual,ep);mem.put(actual,mem.get(actual)|1);
                            ++found;
                        }
                        assert(found && found==child.bootCount);++configs;
                    }
                    copy(dst,in);mem.put(dst+12,(3u<<27)|id);
                    if (id==bridgeSlot && adds==1 && badTranslator) mem.put(dst+8,0);
                }
            }
        }
        event(off,id,0);
    }
    void portCommand(unsigned type,unsigned req,unsigned feature,unsigned id,unsigned len,unsigned out,bool below=false) {
        if (native && !below && type==0x80 && req==6) {
            constexpr uint8_t dev[]={18,1,0,2,9,0,1,64,0xd1,0x18,0x22,0x11,1,0,0,0,0,1};
            constexpr uint8_t cfg[]={9,2,25,0,1,1,0,0xc0,10,9,4,0,0,1,9,0,1,0,7,5,0x81,3,2,0,12};
            assert(!id && ((feature==0x100 && len==18) || (feature==0x200 && (len==9 || len==25))));
            memcpy(data+out,feature==0x100?dev:cfg,len);
            if (boardNative && feature==0x100) mem.put(out+8,0x55010042);
            if (boardNative && feature==0x200) {
                data[out+5]=3;data[out+7]=0xe0;data[out+8]=50;
            }
            return;
        }
        if (native && !below && type==0xa0 && req==6) {
            const uint8_t h[]={9,0x29,uint8_t(nports),9,0,50,0,0,255};
            assert(nports<=7 && len==9 && !id && feature==0x2900);
            memcpy(data+out,h,len);
            if (boardNative) { data[out+3]=237;data[out+5]=5;data[out+6]=10; }
            return;
        }
        if (native && !below && !type && req==9) {
            assert(!id && !feature && !len && selection==1);
            selection=0;
            return;
        }
        if (type==0x80) {
            assert(!id && !feature && ((!req && len==2) || (req==8 && len==1)));
            mem.put(out,req?selection:deviceStatus);return;
        }
        if (type==0xa0) {
            assert(!id && !req && !feature && len==4);
            mem.put(out,hubStatus);return;
        }
        assert(id && id<=(below?downPorts:nports));
        if (below) { assert(downSelected && markedDown);id+=8; }
        auto &status=inserted[id],&change=changes[id];
        if (type==0xa3) {
            assert(!req && !feature && len==4);
            mem.put(out,status|(change<<16));
            if (failDuringStatus) { transaction(failDuringStatus,1);failDuringStatus=0; }
            if (flipAfterStatus==id) { flipAfterStatus=0;status^=1; }
            return;
        }
        if (feature==8) {
            assert(type==0x23 && !len && (req==1 || req==3));
            const uint32_t bit=1u<<(id+(below?8:0));
            if (req==3) {
                assert(!(enabledOutlets&bit) && !status && !change);
                enabledOutlets|=bit;
                if (latchFault==1) return;
                status=0x100;
                if (device[id].bootCount || id==bridge) { status|=1; change=1; }
                if (latchFault==2) status|=8;
            } else {
                assert((enabledOutlets&bit) && !(restoredOutlets&bit) && (status&0x100));
                assert(!device[id].slot);
                restoredOutlets|=bit;
                if (latchFault!=3) { status=0;change=1; }
            }
            return;
        }
        assert(type==0x23 && !len && feature!=8);
        if (req==3) {
            assert(feature==4 && (status&0x101)==0x101);
            const unsigned speed=device[id].speed;
            status|=2|(speed==Low?0x200:speed==High?0x400:0);change|=16;++resets;
        } else {
            assert(req==1);
            if (feature==1) status&=~2u;
            else { assert(feature==16 || feature==17 || feature==20); change&=~(1u<<(feature-16)); }
        }
    }
    void deviceCommand(unsigned slotId,unsigned type,unsigned req,unsigned value,
                       unsigned index,unsigned len,unsigned out) {
        auto &d=device[slot[slotId].port];
        if (type==0x80 && req==6) {
            assert(!index);
            uint8_t dev[]{18,1,0,2,0,0,0,uint8_t(d.mps),1,2,3,4,0,1,0,0,0,1};
            if (d.association) { dev[4]=0xef; dev[5]=2; dev[6]=1; }
            if (bridge && slot[slotId].port==bridge) {dev[4]=9;dev[6]=d.cfg[2]==41?2:1;}
            if (value==0x100) assert(len==8 || len==18);
            else assert(value==0x200 && (len==9 || len==d.cfg[2]));
            memcpy(data+out,value==0x100?dev:d.cfg,len);
        } else if (bridge && slot[slotId].port==bridge) {
            if (type==0x80) {
                assert(!value && !index && ((!req && len==2) || (req==8 && len==1)));
                mem.put(out,req?downSelected:downSupply);
            } else if (!type) {
                assert(req==9 && value==4 && !index && !len && !downSelected && parkedHubs);
                downSelected=value;
            } else if (type==0xa0) {
                assert(downSelected && !index);
                if (!req) { assert(!value && len==4);mem.put(out,downFlags);return; }
                assert(req==6 && value==0x2900 && (len==9 || (len==11 && downPorts>=8)));
                const uint8_t h[]={uint8_t(downPorts<8?9:11),0x29,uint8_t(downPorts),
                    uint8_t(9|((downTt/8-1)<<5)),0,uint8_t(downGood),uint8_t(downMa),0,0xff,0xff,0xff};
                memcpy(data+out,h,len);
                if (shortHub && len==11) ++data[out+5];
            } else portCommand(type,req,value,index,len,out,true);
        } else if (native && type==0x21 && req==9) {
            assert(value==0x200 && len==1 && index<d.cfg[4] && d.features && d.reportReads);
            unsigned j=0;
            while (j<d.bootCount && d.interfaceIds[j]!=index) ++j;
            assert(j<d.bootCount && d.endpoints[j]==0x81);
            assert(data[out]<=31);
            lastMask=data[out];++controlLights;
        } else if (native && ((type==0x21 && req==10) || (type==0xa1 && req==2))) {
            assert(d.features && d.reportReads);
            unsigned k=0;
            while (k<d.bootCount && d.interfaceIds[k]!=index) ++k;
            assert(k<d.bootCount && d.endpoints[k]==0x81);
            if (type==0x21) {assert(!len && !(value&255));idleRates[slotId]=value>>8;}
            else {assert(!value && len==1);data[out]=uint8_t(idleRates[slotId]);}
            ++idleOps;
        } else if (type==0x81) {
            assert(req==6 && value==0x2200 && d.features);
            if (native && index!=d.mouseInterface()) {
                unsigned k=0;
                while (k<d.bootCount && d.interfaceIds[k]!=index) ++k;
                assert(len==63 && k<d.bootCount && d.endpoints[k]==0x81);
                // Standard boot keyboard, no report IDs.
                constexpr uint8_t desc[]={
                  5,1,9,6,0xa1,1,5,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,
                  0x75,1,0x95,8,0x81,2,0x95,1,0x75,8,0x81,1,0x95,5,0x75,1,
                  5,8,0x19,1,0x29,5,0x91,2,0x95,1,0x75,3,0x91,1,0x95,6,0x75,
                  8,0x15,0,0x25,0x65,5,7,0x19,0,0x29,0x65,0x81,0,0xc0};
                static_assert(sizeof desc==63);
                memcpy(data+out,desc,len); ++d.reportReads;
                if (badLightLayout) data[out+31]=9; // Same bits, different Usage Page
            } else d.descriptor(index,len,data+out);
        } else if (type==0 && req==9) {
            assert(!index && value==1 && !len && configs);
            ++d.features;
        } else if (type==0x80) {
            assert(req==8 && !index && !value && len==1 && d.features==1);data[out]=1;
        } else {
            assert(type==0x21 && req==11 && !len && index<d.cfg[4]);
            if (native) {
                assert(value<=1 && d.features && d.reportReads);
                ++d.reportProtocols;
                return;
            }
            assert(value==unsigned(d.enhanced && index==d.mouseInterface()));
            if (value) { assert(d.reportReads); ++d.reportProtocols; }
            assert(d.features && d.features<=d.bootCount && d.interfaceIds[d.features-1]==index);
            ++d.features;
        }
    }
    void ep0(unsigned id) {
        auto &ring=slot[id].ep0;
        unsigned start=ring.take(mem);
        for (unsigned i=0;i<3 && ((mem.get(start+12)>>10)&63)==8;++i) start=ring.take(mem);
        const unsigned ctrl=mem.get(start+12),setup=mem.get(start),high=mem.get(start+4);
        assert(((ctrl>>10)&63)==2 && (ctrl&64) && mem.get(start+8)==8);
        unsigned type=setup&255,req=(setup>>8)&255,value=setup>>16,index=high&65535,len=high>>16;
        const bool light=native && id>1 && type==0x21 && req==9 && value==0x200 && len==1;
        assert(((ctrl>>16)&3)==(light?2u:len?3u:0u));
        const unsigned buf=id==1?buffer:map(id)+0x1600;
        if (len) {
            const unsigned stage=ring.take(mem);
            assert(mem.get(stage)==iova(buf) && !mem.get(stage+4));
            assert((mem.get(stage+8)&0x1ffff)==len && len<=512);
            assert(((mem.get(stage+12)>>10)&63)==3 && bool(mem.get(stage+12)&65536)!=light);
        }
        const unsigned last=ring.take(mem),status=mem.get(last+12);
        assert(((status>>10)&63)==4 && (status&32) && !mem.get(last+8));
        assert(bool(status&65536)==(!len || light));
        if (id==1) portCommand(type,req,value,index,len,buf);
        else deviceCommand(id,type,req,value,index,len,buf);
        event(last,id,1);
    }
    void complete(unsigned id,unsigned which) {
        auto &s=slot[id];auto &pending=s.pending[which];auto &d=device[s.port];
        if (!pending.trb || !d.ep || s.dci[which]!=2*(d.ep&15)+1) return;
        assert(d.size>0 && unsigned(d.size)<=pending.bytes);
        memcpy(data+pending.pointer,d.input,d.size);
        const unsigned remain=pending.bytes-unsigned(d.size);
        event(pending.trb,id,s.dci[which],remain?13:1,remain);
        d.ep=0;pending={};
    }
    void report(unsigned port,unsigned ep,int length,unsigned a,unsigned b=0,unsigned c=0) {
        device[port].packet(ep,length,a,b,c);
        const unsigned id=device[port].slot;
        assert(id);complete(id,0);complete(id,1);
    }
    void intr(unsigned id,unsigned dci) {
        if (native && id>1 && bridgeSlot==id) {
            assert(!branchPending && dci==7 && markedDown && downSelected);
            const auto a=branchIn.take(mem),dst=map(id);
            assert(mem.get(a)==iova(dst+0x1800) && !mem.get(a+4) && mem.get(a+8)==2 &&
                   (mem.get(a+12)&~1u)==((1u<<10)|36u));
            if (!keepBranchCursor)
                mem.put(dst+7*caps.stride+8,iova(dst+0x1200+16*branchIn.position)|unsigned(branchIn.cycle));
            branchPending=a;++branchEvents;
            return;
        }
        if (id==1 && native) {
            assert(!statusPending && dci==3 && markedHub && selection);
            const auto a=statusIn.take(mem);
            assert(mem.get(a)==iova(buffer+0x800) && !mem.get(a+4) && mem.get(a+8)==2 &&
                   (mem.get(a+12)&~1u)==((1u<<10)|36u));
            mem.put(outCtx+3*caps.stride+8,iova(parked+16*statusIn.position)|unsigned(statusIn.cycle));
            statusPending=a;
            ++indications;
            return;
        }
        auto &s=slot[id];
        if (native && dci && dci==s.indicator) {
            const auto a=s.led.take(mem);
            const auto dest=map(id)+0x1e00;
            assert(mem.get(a)==iova(dest) && !mem.get(a+4) && mem.get(a+8)==1 &&
                   (mem.get(a+12)&~1u)==((1u<<10)|32u) && data[dest]<=31);
            lastMask=data[dest];++interruptLights;
            event(a,id,dci);return;
        }
        unsigned which=s.dci[0]==dci?0:1;
        assert(dci && s.dci[which]==dci && !s.pending[which].trb);
        unsigned off=s.in[which].take(mem);
        assert(((mem.get(off+12)>>10)&63)==1 && (mem.get(off+12)&32) && !mem.get(off+4));
        assert(mem.get(off)==iova(map(id)+0x1800+64*which));
        const auto bytes=mem.get(off+8)&0x1ffff;
        assert(bytes>=3 && bytes<=64);
        s.pending[which]={off,map(id)+0x1800+64*which,bytes};
        ++interrupts;complete(id,which);
    }
    bool store32(unsigned off,uint32_t word) {
        assert(held && fences && !(off&3));
        ++writes;
        if (erdpFence) {
            assert(off==ir+28 && !word && fences>erdpFence);
            erdpFence=0;return true;
        }
        if (off==ir+24) {
            assert((word&8) && consumed<produced);
            erdpFence=fences;
            ++consumed;
            assert((word&~8u)==iova(events+16*(consumed%256)));
            reg(off)=word&~8u;return true;
        }
        assert(off>=db && off<=db+20);
        const unsigned id=(off-db)/4;
        if (!id) { assert(!word);execute(); }
        else {
            assert(slot[id].enabled);
            if (word==1) ep0(id);
            else intr(id,word);
        }
        return true;
    }
};

struct Setup {
    Model hw;
    Sink sink{};
    Transport<Model> tx;
    Session<Transport<Model>,Sink> s;
    Setup(unsigned stride=64,unsigned c=0,unsigned e=0,unsigned t=0,bool outlets=false)
        :hw(stride,c,e,t),tx(hw,hw.mem,hw.caps,500,outlets),s(tx,sink,outlets) {}
    bool start(uint64_t g=Model::generation) {
        hw.currentGeneration=g;
        return tx.begin(g,1,1,8,hw.command.position,hw.produced,
                        hw.slot[1].ep0.position,hw.nports);
    }
    bool launch() {
        if (!start() || !s.start(Model::generation,1,1,config(),hub(hw.nports))) return false;
        for (unsigned t=0;t<=220;t+=10) if (!s.poll(t)) return false;
        return true;
    }
};

// Ring crossings are checked from the controller's consumer positions.
// An empty interrupt transfer is pending until the device sends a report.
static void transfers(unsigned stride) {
    Setup f(stride,4,11,15);
    f.hw.attach(1,Keyboard);
    f.hw.attach(2,Mouse,Full);
    assert(f.launch() && f.s.count()==2 && f.hw.markedHub==1);
    assert(f.hw.assigned==2 && f.hw.evaluates==1 && f.hw.configs==2 && f.hw.resets==2);
    assert(f.sink.calls==2 && !f.sink.reports);
    for (unsigned i=0;i<320;++i) {
        f.hw.report(1,0x81,8,2,0,4+i%20);
        f.hw.report(2,0x82,3,1,i&127,0xf0);
        for (unsigned j=0;j<3 && f.sink.reports<2*(i+1);++j) assert(f.s.poll(221+4*i+j));
        assert(f.sink.reports==2*(i+1) && f.sink.key[2]==4+i%20 && f.sink.mouse[1]==(i&127));
    }
    assert(f.hw.produced>512 && f.hw.slot[1].ep0.wraps>1 &&
           f.hw.slot[2].in[0].wraps>=10 && f.hw.slot[3].in[0].wraps>=10);
    f.hw.unplug(1);
    assert(f.s.poll(1700) && f.s.count()==1 && f.hw.closes==1 && !f.sink.key[0]);
    f.hw.attach(1,Keyboard,High);
    for (unsigned t=1800;t<=2000;t+=10) assert(f.s.poll(t));
    assert(f.s.count()==2);
    f.s.stop();f.s.stop();
    assert(f.hw.closes==3 && f.sink.closed==3 && !f.hw.erdpFence);
    assert(f.s.keyboardReports()==320 && f.s.mouseReports()==320);
}
static void receiver() {
    Setup f;
    f.hw.attach(1,3,Full);
    assert(f.launch() && f.s.count()==2 && f.hw.configs==1);
    // The mouse transfer completes first, while the keyboard is pending.
    f.hw.report(1,0x82,3,0x05,0xff,12);
    f.hw.report(1,0x81,8,0,0,4);
    for (unsigned i=0;i<3;++i) assert(f.s.poll(221+i));
    assert(f.sink.reports==2 && f.sink.mouse[0]==5 && f.sink.key[2]==4);
    f.hw.held=false;
    unsigned writes=f.hw.writes;
    assert(!f.s.poll(230) && !f.s.count() && f.sink.closed==2);
    assert(!f.sink.key[2] && !f.sink.mouse[0] && f.hw.writes==writes);
}
static void mixedReceiver(unsigned stride) {
    Setup f(stride);
    f.hw.attach(1,3,Full);
    auto &d=f.hw.device[1];
    d.initReceiver();
    assert(f.launch() && f.s.count()==2 && f.hw.configs==1 && f.hw.ma==100);
    assert(d.features==3 && d.slot==2 && f.hw.interrupts==2);
    assert(f.hw.slot[2].dci[0]==5 && f.hw.slot[2].dci[1]==3);
    f.hw.report(1,0x81,8,0x02,0,4);
    f.hw.report(1,0x82,4,1,0xfe,2);
    assert(f.s.poll(221) && f.sink.key[2]==4 && f.sink.mouse[0]==1);
    // A silent mouse still has its original button down. Press and
    // release the modifier separately without losing the drag.
    f.hw.report(1,0x81,8,0);
    assert(f.s.poll(255) && !f.sink.key[0] && f.sink.mouse[0]==1);
    f.hw.report(1,0x82,3,1,5,6);
    assert(f.s.poll(259) && f.sink.mouse[0]==1 && f.sink.mouse[1]==5);
    f.hw.report(1,0x82,3,0);
    assert(f.s.poll(263) && !f.sink.mouse[0] && f.s.mouseReports()==3 && f.s.keyboardReports()==2);
    f.s.stop();
    assert(f.hw.closes==1 && f.sink.closed==2);
}
static void invalidReceiver() {
    Setup f;
    f.hw.attach(1,3,Full);
    auto &d=f.hw.device[1];
    d.initReceiver();
    d.cfg[27]=0x81; // Vendor IN aliases the keyboard IN.
    f.hw.attach(2,Mouse);
    assert(f.launch() && f.s.count()==1 && f.sink.open[2][Mouse]);
    assert(!d.slot && !d.features && f.hw.assigned==2 && f.hw.configs==1 && f.hw.closes==1);
    assert(!(f.hw.inserted[1]&2) && (f.hw.inserted[1]&0x100));
    f.hw.report(2,0x82,3,0,3,4);
    assert(f.s.poll(221) && f.sink.mouse[1]==3 && f.sink.mouse[2]==4);
    f.s.stop();
}
static void crossing() {
    // Exercise a Link TRB between Setup/Data and Data/Status, and advance
    // both command and event rings while the initial hub command is live.
    for (unsigned t=253;t<=254;++t) {
        Setup f(64,t,t+1,t);
        f.hw.attach(2,3,Full);
        assert(f.launch() && f.hw.command.wraps==1 && f.hw.slot[1].ep0.wraps==1);
        assert(f.hw.produced>256 && f.hw.produced==f.hw.consumed && f.s.count()==2);
        f.hw.report(2,0x81,8,1,0,4);
        f.hw.unplug(2);
        assert(f.s.poll(223) && !f.s.count() && !f.sink.key[2] && f.hw.closes==1);
        assert(f.sink.closed==2 && f.sink.reports==2); // discard the stale key, all-up only
        assert(!f.s.keyboardReports() && !f.s.mouseReports());
        f.s.stop();
    }
}
static void powerGuards() {
    for (unsigned req=1;req<=3;req+=2) {
        Setup f;
        assert(f.start());
        unsigned writes=f.hw.writes;
        assert(!f.tx.control(1,0x23,req,8,1,nullptr,0));
        assert(f.hw.writes==writes && !f.tx.live(Model::generation));
    }
    {
        Setup f;
        f.hw.attach(1,Keyboard);
        f.hw.device[1].cfg[8]=99; // 198 mA > the remaining 100 mA
        f.hw.limit=100;
        assert(!f.launch() && !f.hw.configs && !f.hw.device[1].features && !f.sink.calls);
        assert(f.hw.ma==198 && !f.tx.live(Model::generation));
    }
    {
        Setup f;
        f.hw.attach(1,Keyboard);
        f.hw.attach(2,Mouse,Full);
        assert(f.launch() && f.hw.ma==200);
        const unsigned writes=f.hw.writes;
        f.hw.limit=150;
        assert(!f.s.poll(227) && !f.s.count() && f.sink.closed==2);
        assert(writes==f.hw.writes);
    }
    for (unsigned j=0;j<3;++j) {
        Setup f;
        f.hw.attach(1,Keyboard);
        assert(f.launch());
        f.hw.report(1,0x81,8,2,0,6);
        if (!j) f.hw.deviceStatus=0;
        else if (j==1) f.hw.selection=0;
        else f.hw.hubStatus=2u<<16;
        assert(!f.s.poll(350) && !f.s.count() && !f.sink.key[2]);
        assert(f.sink.closed==1 && f.sink.reports==1);
    }
}
static void staleDevices() {
    const uint32_t marker=0xe6e6e6e6;
    for (unsigned id=2;id<=5;++id) {
        for (unsigned hi=0;hi<2;++hi) {
            Setup f;
            f.hw.mem.put(dcbaa+8*id+4*hi,hi?1:iova(Model::map(id)));
            f.hw.mem.put(Model::map(id),marker);
            assert(!f.start() && !f.hw.writes && f.hw.mem.get(Model::map(id))==marker);
        }
    }
    {
        Setup f;
        f.hw.fault=Fault::DirtySlot;
        f.hw.mem.put(Model::map(2),marker);
        f.hw.attach(1,Keyboard);
        assert(!f.launch() && !f.hw.assigned && f.hw.mem.get(Model::map(2))==marker);
    }
    {
        Setup f;
        f.hw.fault=Fault::LostPacket;
        f.hw.attach(1,Mouse,Full);
        assert(!f.launch() && f.hw.evaluates==1 && !f.hw.configs && !f.sink.calls);
    }
    {
        Setup f;
        f.hw.attach(1,3,Full);
        assert(f.launch() && f.s.count()==2);
        f.hw.report(1,0x81,8,2,0,7);
        assert(f.s.poll(225) && f.sink.key[2]==7);
        // Disconnect and reconnect between scans. The old receiver has an
        // outstanding mouse report; the replacement only has a keyboard.
        f.hw.report(1,0x82,3,1,2,3);
        f.hw.attach(1,Keyboard);
        assert(f.s.poll(226) && !f.s.count() && !f.sink.key[2] && !f.sink.mouse[0]);
        assert(f.hw.closes==1 && f.sink.closed==2 && f.sink.reports==3);
        for (unsigned t=230;t<=550;t+=10) assert(f.s.poll(t));
        assert(f.s.count()==1 && f.hw.assigned==2 && f.hw.device[1].slot==2);
        f.hw.report(1,0x81,8,0,0,5);
        assert(f.s.poll(551) && f.sink.key[2]==5 && f.sink.reports==4);
        f.s.stop();
    }
}
// Error order varies by TT, hub polling interval and xHC. Cover both
// context strides and a full TD residual (no bytes transferred).
static void interruptedRemoval(unsigned stride) {
    Setup f(stride,4,249,15);
    f.hw.attach(1,Keyboard);
    f.hw.attach(2,Mouse,Full);
    assert(f.launch() && f.s.count()==2);
    unsigned now=220;
    for (unsigned i=0;i<48;++i) {
        f.hw.report(1,0x81,8,2,0,4);
        assert(f.s.poll(++now) && f.sink.key[2]==4);
        const unsigned slot=f.hw.device[1].slot;
        assert(slot==2 && f.hw.device[2].slot==3);
        f.hw.unplug(1);
        if (i&1) f.hw.changes[1]|=2;
        const auto before=f.hw.interrupts;
        // Arrive before a new scan, during a regular EP0 scan, or just
        // before Disable Slot completion with another device still alive.
        if (i%3==2) f.hw.failDisable=slot;
        else f.hw.transaction(slot,0,(i&1)?8:0);
        f.hw.report(2,0x82,3,1,10,11);
        now+=i%3?120:1;
        assert(f.s.poll(now) && f.s.count()==1 && !f.hw.failDisable && !f.sink.key[2]);
        assert(f.sink.closed==i+1 && f.hw.closes==i+1 && f.hw.interrupts==before+1);
        assert(f.sink.open[2][Mouse] && f.sink.mouse[1]==10 && f.hw.ma==100);
        assert(!f.hw.mem.get(dcbaa+8*slot) && f.hw.slot[3].enabled);
        f.hw.attach(1,Keyboard);
        for (unsigned k=0;k<32;++k) { now+=10;assert(f.s.poll(now)); }
        assert(f.s.count()==2 && f.hw.ma==200);
    }
    assert(f.s.keyboardReports()==48 && f.s.mouseReports()==48 && f.hw.produced>1024);
    f.s.stop();
    assert(f.tx.live(Model::generation) && !f.hw.ma && f.hw.closes==50);
}
static void interruptedBranch(unsigned stride) {
    for (unsigned j=0;j<4;++j) {
        Setup f(stride);
        f.hw.attach(1,Keyboard);
        f.hw.secondHub(2,15,true);
        f.hw.attach(23,Mouse,Full);
        assert(f.launch());
        for (unsigned t=230;t<=600;t+=10) assert(f.s.poll(t));
        assert(f.s.count()==2 && f.hw.device[23].slot==4);
        f.hw.report(23,0x82,3,3,8,8);
        assert(f.s.poll(601) && f.sink.mouse[0]==3);
        f.hw.unplug(j&1?2:23);f.hw.transaction(4,0,2);
        assert(f.s.poll(j<2?602:750) && !f.sink.mouse[0] && f.s.count()==1);
        assert(f.hw.closes==1+(j&1) && f.hw.torn[0]==23 && f.hw.ma==((j&1)?100u:200u));
        f.hw.report(1,0x81,8,0,0,6);
        assert(f.s.poll(800) && f.sink.key[2]==6);
        f.s.stop();
        assert(f.tx.live(Model::generation) && !f.hw.ma);
    }
}
static void interruptedComposite() {
    for (unsigned i=0;i<5;++i) {
        Setup f;
        f.hw.attach(1,3,Full);
        assert(f.launch() && f.s.count()==2);
        if (i==0) { f.hw.report(1,0x81,8,2,0,7);f.hw.transaction(2,1); }
        if (i==1) { f.hw.transaction(2,0);f.hw.report(1,0x82,3,1,10,8); }
        if (i==2) { f.hw.transaction(2,0);f.hw.transaction(2,1); }
        if (i>=3) { f.hw.report(1,0x81,8,2,0,7);f.hw.failDuringStatus=2; }
        if (i<4) f.hw.unplug(1);
        assert(f.s.poll(221)==(i<4) && !f.s.count());
        assert(!f.s.keyboardReports() && !f.s.mouseReports() && f.sink.closed==2 && f.sink.reports==2);
        assert(!f.sink.key[2] && !f.sink.mouse[0] && !f.hw.failDuringStatus);
        assert(f.tx.live(Model::generation)==(i<4));
        f.s.stop();
    }
}
static void rejectedLoss() {
    for (unsigned i=0;i<24;++i) {
        Setup f;
        f.hw.attach(1,Keyboard);
        assert(f.launch() && f.s.count()==1);
        const auto pending=f.hw.slot[2].pending[0];
        const auto dci=f.hw.slot[2].dci[0],pos=events+16*(f.hw.produced%256);
        assert(pending.trb && dci>1);
        f.hw.unplug(1);
        auto &b=f.hw.inserted[1],&c=f.hw.changes[1];
        if (i==0) b=0x303;              // still enabled
        if (i==1) b=0x101;              // replacement, not an empty socket
        if (i==2) c=0;
        if (i==3) b=0;
        if (i==4) c|=8;
        if (i==5) b|=4;
        if (i==6) b|=16;
        if (i==7) c|=16;
        if (i==8) f.hw.deviceStatus=0;
        if (i==9) f.hw.hubStatus=1;
        if (i==10) f.hw.flipAfterStatus=1;
        if (i==11) f.hw.fault=Fault::EventHigh;
        if (i==12) f.hw.fault=Fault::EventData;
        if (i==13) f.hw.fault=Fault::OldInterrupt;
        if (i==14) f.hw.fault=Fault::EventSlot;
        if (i==15) f.hw.fault=Fault::EventEndpoint;
        if (i==16) f.hw.fault=Fault::Stall;
        if (i==17) f.hw.fault=Fault::PortOverCurrent;
        f.hw.event(pending.trb,2,i==18?1:i==19?0:dci,i==20?3:4,i==21?9:0);
        if (i==22) f.hw.mem.put(pos+12,f.hw.mem.get(pos+12)|0x200000);
        if (i==23) f.hw.event(pending.trb,2,dci,4);
        assert(!f.s.poll(221) && !f.s.count() && !f.s.running() && !f.s.keyboardReports());
        assert(f.s.failure()!=Failure::None && f.sink.closed==1 && !f.tx.live(Model::generation));
        assert(f.hw.mem.get(dcbaa+16)==iova(Model::map(2)));
    }
    // A shutdown with no prior removal must not consume transaction errors
    // as successful releases, even if the controller completed Disable Slot.
    Setup f;
    f.hw.attach(1,Keyboard);
    assert(f.launch());
    f.hw.failDisable=2;f.s.stop();
    assert(!f.tx.live(Model::generation) && !f.hw.failDisable && f.hw.mem.get(dcbaa+16));
}
static void earlyFaults() {
    const Fault faults[]={Fault::OldCommand,Fault::EventSlot,Fault::EventHigh,
                          Fault::Silent,Fault::Revoked,Fault::PortOverCurrent,Fault::Detached};
    for (auto fault:faults) {
        Setup f;f.hw.fault=fault;
        assert(!f.start() && !f.hw.resets);
    }
    const Fault controls[]={Fault::OldControl,Fault::ShortControl,Fault::EventData,Fault::Stall,Fault::Power};
    for (auto fault:controls) {
        Setup f;f.hw.fault=fault;
        f.hw.attach(1,Keyboard);
        assert(!f.launch() && !f.s.count() && !f.sink.reports);
    }
}
static void lateFaults() {
    const Fault faults[]={Fault::OldInterrupt,Fault::EventEndpoint,Fault::EventData,
        Fault::EventSlot,Fault::EventHigh,Fault::Stall,Fault::PortOverCurrent,Fault::Detached};
    for (auto fault:faults) {
        Setup f;
        f.hw.attach(1,Keyboard);
        assert(f.launch() && f.s.count()==1);
        f.hw.fault=fault;
        f.hw.report(1,0x81,8,3,0,4);
        for (unsigned i=0;f.s.running() && i<4;++i) f.s.poll(221+i);
        assert(!f.s.running() && !f.s.count() && !f.sink.key[2] && f.sink.closed==1);
        assert(f.sink.reports==1); // all-up only
        assert(!f.s.keyboardReports() && !f.s.mouseReports());
    }
}
static void subordinate(unsigned stride,unsigned port,bool multi) {
    Setup f(stride,4,11,15);
    f.hw.attach(1,Keyboard,Low);
    f.hw.secondHub(2,port,multi);
    f.hw.attach(8+port,Mouse,Full);
    assert(f.launch());
    for (unsigned t=230;t<=600;t+=10) assert(f.s.poll(t));
    assert(f.s.count()==2 && f.sink.open[1][Keyboard] && f.sink.open[16+port][Mouse]);
    assert(f.hw.markedDown==1 && f.hw.bridgeSlot==3 && f.hw.assigned==3);
    assert(f.s.secondaryPorts()==port && f.s.secondaryInputs()==1 && !f.s.wheels());
    f.hw.report(8+port,0x82,3,1,6,7);
    assert(f.s.poll(601) && f.sink.mouse[0]==1);
    // Do not leak a stale frame after a second-tier change. A disconnect
    // at the dock level closes the child before freeing its TT.
    f.hw.report(8+port,0x82,3,1,6,7);
    f.hw.unplug(8+port);
    assert(f.s.poll(602) && f.s.count()==1 && !f.sink.mouse[0] && !f.sink.open[16+port][Mouse]);
    f.hw.attach(8+port,Keyboard,Low);
    for (unsigned t=610;t<=900;t+=10) assert(f.s.poll(t));
    assert(f.s.count()==2 && f.sink.open[16+port][Keyboard] && f.s.secondaryInputs()==2);
    f.hw.unplug(2);
    assert(f.s.poll(1100) && f.s.count()==1 && !f.sink.open[16+port][Keyboard]);
    assert(f.hw.closes==3 && !f.hw.bridgeSlot && f.hw.torn[1]==8+port && f.hw.torn[2]==2);
    f.hw.secondHub(2,2);
    f.hw.attach(9,Mouse,High);
    for (unsigned t=1110;t<=1650;t+=10) assert(f.s.poll(t));
    assert(f.s.count()==2 && f.hw.bridgeSlot==3 && f.sink.open[17][Mouse] && f.s.secondaryInputs()==3);
    f.s.stop();
    assert(!f.s.count() && f.hw.closes==6 && f.hw.torn[5]==2);
    assert(f.tx.live(Model::generation) && !f.hw.ma);
}
static void badHubs() {
    for (unsigned error=0;error<11;++error) {
        Setup f;
        f.hw.secondHub(1,8);
        f.hw.attach(9,Keyboard,Low);
        switch (error) {
        case 0:f.hw.device[1].cfg[7]=0x80;break;
        case 1:f.hw.device[1].cfg[8]=51;break;
        case 2:f.hw.downSupply=0;break;
        case 3:f.hw.shortHub=true;break;
        case 4:f.hw.downMa=101;break;
        case 5:f.hw.downFlags=2;break;
        case 6:f.hw.badChildAddress=true;break;
        case 7:f.hw.badTranslator=true;break;
        case 8:f.hw.device[9].cfg[8]=51;break;
        case 9:f.hw.changes[10]=8;break;
        case 10:f.hw.limit=199;break;
        }
        bool ok=f.launch();
        for (unsigned t=230;ok && t<=700;t+=10) ok=f.s.poll(t);
        assert(!f.s.count() && !f.sink.calls && !f.sink.reports);
        if (error<=2) assert(ok && !f.hw.parkedHubs && !f.hw.downSelected && f.hw.closes==1);
        else assert(!ok);
        f.s.stop();
    }
    for (unsigned error=0;error<4;++error) {
        Setup f;
        f.hw.secondHub(1,1);
        f.hw.attach(9,Mouse,Full);
        assert(f.launch());
        for (unsigned t=230;t<=600;t+=10) assert(f.s.poll(t));
        assert(f.s.count()==1);
        f.hw.report(9,0x82,3,1,1,2);
        if (error==0) f.hw.unplug(1);
        if (error==1) f.hw.changes[1]=1;
        if (error==2) f.hw.downSupply=0;
        if (error==3) f.hw.downFlags=1;
        assert(!f.s.poll(error<2?601:720));
        assert(f.sink.reports==1 && !f.s.mouseReports() && !f.s.count() && !f.sink.mouse[0]);
    }
}
static void outlets() {
    using C=HubDetails::Control;
    for (unsigned mode=0;mode<=13;++mode) {
        const bool grant=mode!=1;
        Setup f(64,2,2,3,grant);
        f.hw.attach(1,Keyboard,Low);
        f.hw.inserted[1]=f.hw.changes[1]=0;
        f.hw.inserted[2]=0x100;
        auto h=hub(2);
        switch(mode) {
        case 2:h.power=C::Ganged;break;
        case 3:h.protection=C::Ganged;break;
        case 4:h.protection=C::Absent;break;
        case 5:f.hw.changes[2]=8;break;
        case 6:f.hw.inserted[1]=1;break;
        case 7:case 8:case 9:f.hw.latchFault=mode-6;break;
        case 10:f.hw.changes[1]=1;break;
        default:break;
        }
        assert(f.start() && f.s.start(Model::generation,1,1,config(),h));
        bool valid=true;
        for (unsigned t=0;t<=410 && valid;t+=10) {
            valid=f.s.poll(t);
            if (t<100) assert(!f.hw.resets);
            if (mode==11 && t==0) f.hw.held=false;
        }
        if (mode==0 || mode==9 || mode==12 || mode==13) {
            assert(valid && f.s.count()==1 && f.hw.enabledOutlets==2 && !f.hw.restoredOutlets);
            assert(f.s.switchesIssued()==2 && f.s.switchesPending()==2);
            if (mode==12) f.hw.changes[1]=1;
            if (mode==13) f.hw.deviceStatus=0;
            f.s.stop();
            assert(f.hw.restoredOutlets==(mode>=12?0u:2u) && f.s.switchesPending()==(mode==0?0u:2u));
            assert((f.s.failure()==Failure::None)==(mode==0));
        } else if (mode<5) {
            assert(valid && !f.s.count() && !f.hw.enabledOutlets && !f.s.switchesIssued());
            f.s.stop();
        } else {
            assert(!valid && !f.s.count() && !f.hw.restoredOutlets);
            assert(f.s.switchesPending()==((mode==7 || mode==8 || mode==11)?2u:0u));
        }
        f.s.stop();
    }
    {
        Setup f(32,0,0,0,true);
        f.hw.secondHub(1,2);
        f.hw.attach(9,Mouse,Full);
        f.hw.inserted[2]=0x100;
        const unsigned empty[]={1,9,10};
        for (unsigned id:empty) f.hw.inserted[id]=f.hw.changes[id]=0;
        assert(f.launch());
        for (unsigned t=230;t<=750;t+=10) assert(f.s.poll(t));
        assert(f.s.count()==1 && f.sink.open[17][Mouse] && f.hw.enabledOutlets==0x60002);
        f.s.stop();
        assert(f.s.failure()==Failure::None && f.hw.enabledOutlets==f.hw.restoredOutlets);
        assert(!f.s.switchesPending() && f.s.switchesIssued()==0x60002);
    }
    {
        Setup f(32,0,0,0,true);
        assert(f.start());
        const auto before=f.hw.writes;
        assert(!f.tx.control(1,0x23,3,8,1,nullptr,0) && f.hw.writes==before);
    }
}
static void reportBoundaries() {
    for (unsigned i=0;i<6;++i) {
        Setup f;
        f.hw.attach(1,Keyboard|Mouse,Full);
        assert(f.launch() && f.hw.device[1].reportReads==1 && !f.hw.device[1].reportProtocols);
        const auto slot=f.hw.device[1].slot;
        const auto before=f.hw.writes;
        uint8_t data[512]{};
        switch (i) {
        case 0:assert(!f.tx.control(slot,0x81,6,0x2200,1,data,63));break;
        case 1:assert(!f.tx.control(slot,0x81,6,0x2200,0,data,63));break;
        case 2:assert(!f.tx.control(slot,0x81,6,0x2200,1,data,513));break;
        case 3:assert(!f.tx.control(slot,0x21,11,1,1,nullptr,0));break;
        case 4:assert(!f.tx.control(slot,0x21,11,1,0,nullptr,0));break;
        case 5:assert(!f.tx.control(slot,0x21,9,0x200,1,data,1));break;
        }
        assert(f.hw.writes==before);
        assert(!f.s.poll(221) && !f.s.count());
    }
}
int main() {
    interruptedRemoval(32);interruptedRemoval(64);interruptedBranch(32);interruptedBranch(64);
    interruptedComposite();rejectedLoss();
    subordinate(32,1,false);subordinate(64,7,true);subordinate(64,15,false);badHubs();
    transfers(64);transfers(32);receiver();crossing();powerGuards();staleDevices();earlyFaults();lateFaults();
    mixedReceiver(32);mixedReceiver(64);invalidReceiver();reportBoundaries();outlets();
    return 0;
}
