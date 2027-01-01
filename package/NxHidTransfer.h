// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB2 xHC: transport for a single FS/LS boot HID device or one
// HS single-TT hub and four more slots shared by HID and one HS subhub.
// No bus-master enable, port power, link mode, clock or DMA ownership here.
// The owner keeps the same guarded window and bounds every access, including
// the time spent polling for completions. A failed lease never resumes.
#pragma once
#include "NxHidContexts.h"
#include "NxHubHid.h"
#include "NxXhci.h"

namespace nx_usb::xhci::hid {
template<class Bus>
class Transport {
    struct Cursor {
        unsigned base=0, count=0, next=0, cycle=1;
        unsigned at() const { return base+16*next; }
    };
    struct Pipe {
        Cursor ring{};
        Endpoint ep{};
        unsigned ptr=0, bytes=0;
        bool waiting=false, completed=false, descriptor=false, protocol=false;
    };
    struct Child {
        unsigned port=0,speed=0,n=0,ma=0;
        Cursor ep0{};
        Pipe pipes[2]{};
        Endpoint indicator{};
        Cursor indicatorRing{};
        bool fault=false;
    };
    struct Event {
        unsigned ptr=0, residual=0, kind=0, id=0, slot=0, code=0;
    };
    Bus &bus;
    Area mem;
    Caps caps;
    Contexts ctx;
    Cursor cmd{},ep0{};
    Child devices[4]{};
    // Only the native hub path owns this ring. It has no mapping to a
    // request's IOMemoryDescriptor. The hub bitmap is at most two bytes.
    static constexpr unsigned statusBuffer=buffer+0x800;
    static_assert(statusBuffer>=parked+16*parkedSize && statusBuffer+1024<=scratch);
    Pipe statusPipe{},branchPipe{};
    bool hostNative=false, stoppingHub=false, disablingBranch=false;
    uint64_t epoch=0;
    unsigned root=0,tt=0,ports=0,dequeue=0,phase=1,total=0;
    unsigned perPort, directSpeed=0;
    unsigned forkSlot=0,forkRoute=0,forkPorts=0,forkBits=0,forkConfig=0;
    bool forkSelected=false;
    bool outlets=false;
    uint32_t switched=0;
    unsigned powerSlot=0,powerPort=0,powerOp=0;
    bool selected=false;
    bool invalid=false, releasing=false;
    unsigned lastCode=0, lastPort=0;
    bool fail() { invalid=true; return false; }
    bool valid() {
        return (!invalid && epoch && bus.live(epoch) && bus.power(total)) || fail();
    }
    bool read(unsigned reg,uint32_t &v) {
        return (region(reg,4) && valid() && bus.load32(reg,v) && v!=UINT32_MAX) || fail();
    }
    bool write(unsigned reg,uint32_t v) {
        return (region(reg,4) && valid() && bus.store32(reg,v)) || fail();
    }
    bool healthy() {
        uint32_t st=0,p=0;
        // HCHalted, HSE, SSS, RSS, SRE, CNR and HCE. A change on the
        // upstream port invalidates every outstanding downstream report.
        if (!read(caps.op+4,st) || (st&0x1f05) || !read(caps.port(root),p)) return fail();
        lastPort=p;
        const auto expected=0x203u|((directSpeed?directSpeed:High)<<10);
        return ((p&0x3fff)==expected && !(p&0x80fe0000)) || fail();
    }
    static unsigned slotBase(unsigned slot) { return 0x18000+(slot-2)*0x2000; }
    bool freeSlot(unsigned slot) const {
        return slot>=2 && slot<=5 && !mem.get(dcbaa+slot*8) && !mem.get(dcbaa+slot*8+4);
    }
    static unsigned dci(const Endpoint &ep) { return 2u*(ep.address&15u)+1; }
    Child *find(unsigned slot) {
        if (directSpeed) return slot==1?devices:nullptr;
        if (slot<2 || slot>5 || !devices[slot-2].port) return nullptr;
        return &devices[slot-2];
    }
    static bool same(const Endpoint &a,const Endpoint &b) {
        return a.address==b.address && a.protocol==b.protocol && a.packet==b.packet &&
               a.interface==b.interface && a.interval==b.interval && a.reportBytes==b.reportBytes;
    }
    void clear(unsigned start,unsigned bytes) {
        for(unsigned j=0;j<bytes;++j) mem.p[start+j]=0;
    }
    // Fill a TD with its first TRB hidden from the consumer until the
    // payload, later stages and any wrapping Link TRB have been published.
    unsigned push(Cursor &c,uint32_t lo,uint32_t hi,uint32_t size,uint32_t flags,bool hide) {
        const unsigned pos=c.at();
        mem.trb(pos,lo,hi,size,flags|(c.cycle^unsigned(hide)));
        if (++c.next==c.count-1) {
            mem.trb(c.at(),iova(c.base),0,0,(6u<<10)|2u|c.cycle);
            c.next=0; c.cycle^=1;
        }
        return pos;
    }
    bool door(unsigned ptr,unsigned slot,unsigned target) {
        if (!healthy()) return false;
        bus.fence();
        mem.p[ptr+12]^=1;
        bus.fence();
        return write(caps.door+4*slot,target);
    }
    // ERDP always points into this one segment. No addresses in events
    // are dereferenced; only exact software-owned TRB addresses can match.
    int pop(Event &e) {
        if (!healthy()) return -1;
        const unsigned pos=events+16*dequeue;
        if ((mem.p[pos+12]&1)!=phase) return 0;
        bus.fence();
        uint32_t a=mem.get(pos),b=mem.get(pos+4),c=mem.get(pos+8),d=mem.get(pos+12);
        e={a,c&0xffffff,(d>>10)&63,(d>>16)&31,d>>24,c>>24};
        lastCode=e.code;
        if ((d&1)!=phase || b || (d&4) || (e.code==4 && (d&0x00e003fe)) ||
            (e.kind!=32 && e.kind!=33 && e.kind!=34)) {
            fail(); return -1;
        }
        if (++dequeue==ringSize) { dequeue=0;phase^=1; }
        bus.fence();
        if (!write(caps.ir()+24,iova(events+dequeue*16)|8)) return -1;
        bus.fence();
        if (!write(caps.ir()+28,0)) return -1;
        return 1;
    }
    bool other(const Event &e) {
        if (e.kind==34) {
            // Never clear or service a companion port here.
            const unsigned id=e.ptr>>24;
            uint32_t v=0;
            return (id && id!=root && id<=caps.ports && !(e.ptr&0xffffff) && e.code==1 &&
                    read(caps.port(id),v) && !(v&0x100008)) || fail();
        }
        const bool second=forkSlot && e.slot==forkSlot && forkPorts && branchPipe.ep.address;
        if (hostNative && e.kind==32 && (e.slot==1 || second) &&
            e.id==dci(second?branchPipe.ep:statusPipe.ep)) {
            auto &p=second?branchPipe:statusPipe;
            if (!p.waiting || p.completed || iova(p.ptr)!=e.ptr || e.residual>p.ep.packet) return fail();
            if ((second?disablingBranch:stoppingHub) && (e.code==26 || e.code==27)) {
                p.waiting=false;return true;
            }
            if (second && e.code==4) {
                auto *d=find(e.slot);
                if (!d || releasing) return fail();
                d->fault=true;p.waiting=false;return true;
            }
            if ((e.code!=1 && e.code!=13) || ((e.code==1)!=(e.residual==0)) ||
                p.ep.packet-e.residual<((second?forkPorts:ports)+8)/8 || p.ep.packet-e.residual>2) return fail();
            p.bytes=p.ep.packet-e.residual;
            p.waiting=false; p.completed=true;
            return true;
        }
        Child *ch=find(e.slot);
        if (!ch || e.kind!=32 || (e.code!=1 && e.code!=13 && e.code!=4)) return fail();
        for (unsigned j=0;j<ch->n;++j) {
            auto &p=ch->pipes[j];
            if (e.id!=dci(p.ep)) continue;
            if (!p.waiting || p.completed || iova(p.ptr)!=e.ptr || e.residual>p.ep.packet)
                return fail();
            if (e.code==4) {
                // xHCI USB Transaction Error. The hub class worker must prove
                // an actual disconnect. Never reset or retry this endpoint.
                if (directSpeed || releasing || !ch->port || e.slot==forkSlot || !p.protocol)
                    return fail();
                ch->fault=true;
                for (auto &q:ch->pipes) { q.completed=false; q.bytes=0; }
            } else if (e.residual==p.ep.packet || ((e.code==1)!=(e.residual==0))) return fail();
            if (ch->fault) { p.waiting=false; return true; }
            p.bytes=p.ep.packet-e.residual;
            p.waiting=false; p.completed=true;
            return true;
        }
        return fail();
    }
    bool wait(unsigned pos,unsigned slot,unsigned *enabled=nullptr,bool transfer=false) {
        for(unsigned j=0;j<4000;++j) {
            Event event{};
            int n=pop(event);
            if(n<0) return false;
            if(!n) { bus.delayUs(100); continue; }
            if (event.kind==34 || (event.kind==32 && event.id>1)) {
                if (!other(event)) return false;
                continue;
            }
            if (event.kind!=(transfer?32u:33u) || event.ptr!=iova(pos) ||
                event.code!=1 || event.residual || (transfer && event.id!=1)) return fail();
            if (enabled) {
                if (event.slot<2 || event.slot>5 || find(event.slot)) return fail();
                *enabled=event.slot;
            } else if (event.slot!=slot) return fail();
            return healthy();
        }
        return fail();
    }
    bool command(unsigned kind,unsigned slot,unsigned *enabled=nullptr) {
        if (!healthy()) return false;
        unsigned arg=kind>=11?iova(inCtx):0;
        unsigned at=push(cmd,arg,0,0,(kind<<10)|(slot<<24)|(kind==9?caps.hsSlot<<16:0),true);
        return door(at,0,0) && wait(at,slot,enabled);
    }
    static bool portRequest(unsigned numPorts,unsigned type,unsigned req,unsigned val,unsigned idx,unsigned bytes) {
        if (!idx || idx>numPorts) return false;
        if (type==0xa3) return req==0 && !val && bytes==4;
        return type==0x23 && !bytes && ((req==3 && val==4) ||
               (req==1 && (val==1 || val==16 || val==17 || val==20)));
    }
    bool allowed(unsigned slot,unsigned type,unsigned req,unsigned val,unsigned idx,unsigned bytes) {
        if (type==0x23 && val==8)
            return outlets && !directSpeed && !bytes && powerSlot && slot==powerSlot &&
                   idx==powerPort && req==powerOp;
        if (slot==1 && !directSpeed) {
            if (type==0) return releasing && req==9 && !val && !idx && !bytes;
            if (type==0x80) return !val && !idx && ((!req && bytes==2) || (req==8 && bytes==1));
            if (type==0xa0) return req==0 && !val && !idx && bytes==4;
            return portRequest(ports,type,req,val,idx,bytes);
        }
        auto *child=find(slot);
        if (!child) return false;
        if (forkSlot && slot==forkSlot) {
            if (type==0x80) return !val && !idx && ((!req && bytes==2) || (req==8 && bytes==1));
            if (type==0 && !forkSelected && req==9 && val==forkConfig && !idx && !bytes) {
                forkSelected=true;
                return true;
            }
            if (!forkSelected) return false;
            if (type==0xa0 && !idx) {
                if (!req) return !val && bytes==4;
                return !forkPorts && req==6 && val==0x2900 && (bytes==9 || bytes==11);
            }
            return portRequest(forkPorts,type,req,val,idx,bytes);
        }
        if (child->speed==High && !child->n && !directSpeed && child->port<=15 &&
            type==0x80 && !val && !idx && ((!req && bytes==2) || (req==8 && bytes==1))) return true;
        if (type==0x80 && req==6 && !idx && !child->n)
            return (val==0x100 && (bytes==8 || bytes==18)) ||
                   (val==0x200 && bytes>=9 && bytes<=Device::maxBytes);
        if (directSpeed && type==0x80 && req==8) return bytes==1 && !val && !idx;
        if (!child->n) return false;
        if (directSpeed && type==0 && req==9)
            return !bytes && !idx && (releasing ? selected && !val : !selected && val && val<=255);
        if (type==0 && req==9) return !bytes && val && val<=255 && !idx;
        if (type==0x80 && req==8) return bytes==1 && !val && !idx;
        for (unsigned j=0;j<child->n;++j) {
            auto &p=child->pipes[j];
            if (p.ep.interface!=idx || p.protocol) continue;
            if (type==0x81 && req==6 && val==0x2200 && p.ep.protocol==Mouse &&
                !p.descriptor && bytes==p.ep.reportBytes && Pointer::candidate(bytes,p.ep.packet)) {
                p.descriptor=true;
                return true;
            }
            if (type==0x21 && req==11 && !bytes && (!val || (val==1 && p.descriptor))) {
                p.protocol=true;
                return true;
            }
        }
        return false;
    }
public:
    Transport(Bus &b,Area m,Caps c,unsigned limit=500,bool portsGranted=false):
        bus(b),mem(m),caps(c),ctx(m,c),perPort(limit),outlets(portsGranted && limit==500) {}
    Transport(const Transport &)=delete;
    Transport &operator=(const Transport &)=delete;
    unsigned completion() const {return lastCode;}
    unsigned portStatus() const {return lastPort;}
    bool quarantined(unsigned slot) {
        const auto *d=find(slot);
        return !d || d->fault;
    }
    bool begin(uint64_t generation,unsigned hubSlot,unsigned rootPort,unsigned ttBits,
               unsigned firstCommand,unsigned firstEvent,unsigned firstControl,unsigned numPorts) {
        if (invalid || epoch || !mem.p || !generation || (perPort!=100 && perPort!=500) ||
            hubSlot!=1 || !rootPort || rootPort!=caps.usb2 ||
            rootPort>caps.ports || caps.pads>17 || !numPorts || numPorts>15 ||
            !ttBits || ttBits>32 || (ttBits&7) || firstCommand>=ringSize-1 ||
            firstControl>=ringSize-1 || firstEvent>=ringSize) return fail();
        for(unsigned id=2;id<=5;++id) if(!freeSlot(id)) return fail();
        epoch=generation; root=rootPort; tt=ttBits; ports=numPorts;
        cmd={commands,ringSize,firstCommand,1};
        ep0={xhci::control,ringSize,firstControl,1};
        dequeue=firstEvent;
        uint32_t v=0;
        return (healthy() && read(4,v) && (v&255)>=5 && read(caps.op+0x38,v) && (v&255)==5 &&
                ctx.hub(root,ports,tt) && command(12,1) && ctx.hubConfigured(root,ports,tt)) || fail();
    }
    // Continue the just-addressed slot 1. No second Enable Slot, hub
    // descriptor, port feature or transaction translator is involved.
    bool beginRoot(uint64_t generation,unsigned rootPort,unsigned speed,
                   unsigned firstCommand,unsigned firstEvent) {
        if (invalid || epoch || !mem.p || !generation || perPort!=100 ||
            rootPort!=caps.usb2 || !rootPort || rootPort>caps.ports || caps.pads>17 ||
            firstCommand!=3 || firstEvent>=ringSize || !ctx.rootAddressed(speed,8) ||
            mem.get(outCtx+caps.stride+8)!=(iova(xhci::control)|1)) return fail();
        epoch=generation; root=rootPort; directSpeed=speed;
        devices[0].speed=speed;
        cmd={commands,ringSize,firstCommand,1};
        ep0={xhci::control,ringSize,0,1};
        dequeue=firstEvent;
        uint32_t v=0;
        if (!healthy() || !read(4,v) || (v&255)<5 || !read(caps.op+0x38,v) || (v&255)!=5)
            return fail();
        clear(Contexts::child(2),0x2000);
        return healthy();
    }
    bool unresolved() const { return directSpeed && selected; }
    bool live(uint64_t generation) { return (generation==epoch && healthy()) || fail(); }
    bool control(unsigned slot,unsigned type,unsigned req,unsigned val,unsigned index,uint8_t *data,unsigned bytes) {
        if (!healthy() || !allowed(slot,type,req,val,index,bytes) || (bytes && !data)) return fail();
        return ep0Transfer(slot,type,req,val,index,data,bytes);
    }
private:
    bool ep0Transfer(unsigned slot,unsigned type,unsigned req,unsigned val,unsigned index,uint8_t *data,unsigned bytes) {
        if (bytes>Device::maxBytes || (bytes && (!data || !(type&128))) || !slot ||
            (slot!=1 && !find(slot))) return fail();
        Cursor &ring=slot==1?ep0:find(slot)->ep0;
        unsigned addr=slot==1?buffer:slotBase(slot)+0x1600;
        if (bytes) clear(addr,bytes);
        const unsigned start=push(ring,type|(req<<8)|(val<<16),index|(bytes<<16),8,
                                  (2u<<10)|64|(bytes?3u<<16:0u),true);
        if(bytes) push(ring,iova(addr),0,bytes,(3u<<10)|(1u<<16)|4,false);
        const unsigned end=push(ring,0,0,0,(4u<<10)|32|(bytes?0u:1u<<16),false);
        if (directSpeed && !type && req==9 && val) selected=true;
        if (!door(start,slot,1) || !wait(end,slot,nullptr,true)) return false;
        bus.fence();
        for(unsigned j=0;j<bytes;++j)data[j]=mem.p[addr+j];
        return healthy();
    }
public:
#include "NxHidNative.inc"
    // Only the HID class worker can open the request grammar, for one
    // port on a confirmed external hub. No root PORTSC or TCPC changes.
    bool outlet(unsigned slot,unsigned port,bool enable) {
        const bool below=forkSlot && slot==forkSlot;
        if (!outlets || directSpeed || releasing || powerSlot || !port || port>15 ||
            (!below && slot!=1) || port>(below?forkPorts:ports) ||
            (below && !ctx.branchConfigured()) || !ctx.hubConfigured(root,ports,tt) || !healthy())
            return fail();
        const uint32_t bit=1u<<(port+(below?16:0));
        if (bool(switched&bit)==enable) return fail();
        powerSlot=slot; powerPort=port; powerOp=enable?3:1;
        const bool ok=control(slot,0x23,powerOp,8,port,nullptr,0);
        powerSlot=powerPort=powerOp=0;
        if (!ok) return false;
        switched^=bit;
        return true;
    }
    unsigned address(unsigned hubSlot,unsigned rootPort,unsigned port,unsigned speed,unsigned ttBits) {
        const bool below=forkSlot && hubSlot==forkSlot;
        if (directSpeed || !healthy() || (!below && hubSlot!=1) || rootPort!=root || !port ||
            port>(below?forkPorts:ports) || ttBits!=(below?forkBits:tt) ||
            speed<1 || speed>3 || !bus.power(total+100) ||
            (below && !ctx.branchConfigured())) {fail(); return 0;}
        if (below) port=forkRoute|(port<<4);
        for(const auto &d:devices) if(d.port==port) {fail(); return 0;}
        unsigned slot=0;
        if(!command(9,0,&slot)) return 0;
        if(!freeSlot(slot)) {fail();return 0;}
        auto &d=devices[slot-2];
        d.port=port; d.speed=speed; d.ma=100; total+=100;
        clear(slotBase(slot),0x2000);
        d.ep0={slotBase(slot)+0x1000,32,0,1};
        if (!ctx.address(slot,root,port,speed,ttBits) || !command(11,slot) ||
            !ctx.addressed(slot,root,port,speed)) {fail();return 0;}
        return slot;
    }
    bool branch(unsigned slot,const HubConfig &cfg) {
        auto *d=find(slot);
        // The device was reserved as one unit load during Address Device.
        // The second tier must be externally powered and stay within that
        // reservation. Downstream HID loads are still charged to the total.
        if (!d || d->speed!=High || d->n || d->ma!=100 || d->port>15 ||
            directSpeed || perPort!=500 || forkSlot || !healthy() ||
            !ctx.prepareBranch(slot,d->port,cfg) || !command(12,slot) || !ctx.branchParked())
            return fail();
        forkSlot=slot; forkRoute=d->port; forkConfig=cfg.number;
        if (hostNative) {
            branchPipe.ep={0,0,cfg.endpoint,cfg.packet,cfg.interval,0};
            branchPipe.ring={Contexts::ring(slot,1),32,0,1};
        }
        return healthy();
    }
    bool translator(unsigned slot,const HubDetails &details) {
        if (!forkSlot || slot!=forkSlot || !forkSelected || forkPorts || !healthy() ||
            !ctx.markBranch(slot,details.ports,details.ttBits) || !command(12,slot) ||
            !ctx.branchConfigured()) return fail();
        forkPorts=details.ports; forkBits=details.ttBits;
        return healthy();
    }
    bool packet(unsigned slot,unsigned mps) {
        Child *ch=find(slot);
        if (directSpeed) return (ch && !ch->n && healthy() && ctx.rootPacket(mps) &&
            command(13,slot) && ctx.rootAddressed(Full,mps)) || fail();
        return (ch && !ch->n && ch->speed==Full && Device::packet(Full,mps) && healthy() &&
                ctx.packet(slot,mps) && command(13,slot) && ctx.addressed(slot,root,ch->port,Full) &&
                (mem.get(Contexts::child(slot)+caps.stride+4)>>16)==mps) || fail();
    }
    bool configure(unsigned slot,const Endpoint *eps,unsigned count,unsigned ma,
                   const Endpoint *lamp=nullptr) {
        Child *d=find(slot);
        if (lamp && (!hostNative || directSpeed || releasing)) return fail();
        if (!d || d->n || !eps || !count || count>2 || ma>perPort || (d->port>15 && ma>100) ||
            slot==forkSlot || !healthy()) return fail();
        unsigned budget=total-d->ma+(ma<100?100:ma);
        if (!bus.power(budget)) return fail();
        total=budget; d->ma=ma<100?100:ma;
        if (directSpeed) {
            if (!ctx.rootConfigure(directSpeed,eps,count) || !command(12,1) ||
                !ctx.rootConfigured(directSpeed,eps,count)) return fail();
        } else if (!ctx.configure(slot,eps,count,lamp) || !command(12,slot) ||
                   !ctx.configured(slot,eps,count,lamp)) return fail();
        if (lamp) {
            d->indicator=*lamp;
            d->indicatorRing={Contexts::indicatorRing(slot),32,0,1};
        }
        for(unsigned j=0;j<count;++j) {
            d->pipes[j].ep=eps[j];
            d->pipes[j].ring={Contexts::ring(directSpeed?2:slot,j+1),32,0,1};
        }
        d->n=count;
        return healthy();
    }
    int interrupt(unsigned slot,const Endpoint &ep,uint8_t *dst,unsigned capacity,bool once=false) {
        auto *d=find(slot);
        if(!d || !dst || capacity<ep.packet || !ep.packet || ep.packet>64 || !healthy()) {fail();return -1;}
        for(unsigned n=0;n<16;++n) {
            Event event{};
            const int rc=pop(event);
            if (rc<0 || (rc && !other(event))) return -1;
            if (!rc) break;
        }
        for(unsigned j=0;j<d->n;++j) {
            Pipe &p=d->pipes[j];
            if (!same(p.ep,ep)) continue;
            if (d->fault) return lostTransfer;
            if (p.waiting) return 0;
            const unsigned addr=Contexts::input(directSpeed?2:slot,j);
            unsigned got=0;
            if (p.completed) {
                bus.fence();
                got=p.bytes;
                for(unsigned k=0;k<got;++k)dst[k]=mem.p[addr+k];
                p.completed=false;
                if (once && hostNative) {
                    clear(addr,ep.packet);
                    return healthy()?int(got):-1;
                }
            }
            clear(addr,ep.packet);
            p.ptr=push(p.ring,iova(addr),0,ep.packet,(1u<<10)|36,true);
            p.waiting=true;
            return door(p.ptr,slot,dci(ep))?int(got):-1;
        }
        fail(); return -1;
    }
    void close(unsigned slot,bool removed) {
        auto *d=find(slot);
        if (directSpeed || !d || !healthy() || (d->fault && !removed)) {fail();return;}
        if (slot==forkSlot) for (const auto &child:devices) if (child.port>15) {fail();return;}
        // Disable Slot fences the branch interrupt ring and all pipe
        // contexts. Consume late status and stopped events before reuse.
        disablingBranch=hostNative && slot==forkSlot;
        if (!command(10,slot) || (d->fault && !removed)) {fail();return;}
        disablingBranch=false;
        bus.fence();
        mem.put(dcbaa+8*slot,0);mem.put(dcbaa+8*slot+4,0);
        if (slot==forkSlot) {
            if (!ctx.forgetBranch(slot)) {fail();return;}
            forkSlot=forkRoute=forkPorts=forkConfig=forkBits=0;
            forkSelected=false;branchPipe={};
        }
        total-=d->ma;
        clear(slotBase(slot),0x2000);
        *d={};
        bus.fence();
    }
    bool finish() {
        if (hostNative && !retireBitmap()) return fail();
        if (switched || !healthy() || releasing || (directSpeed ? (!selected || total!=100) : total!=0))
            return fail();
        for(unsigned id=2;id<=5;++id) if(find(id) || !freeSlot(id)) return fail();
        releasing=true;
        uint8_t active=255;
        if (!control(1,0,9,0,0,nullptr,0) || !control(1,0x80,8,0,0,&active,1) ||
            active || !command(10,1)) return fail();
        bus.fence();
        selected=false;
        invalid=true;
        return true;
    }
};
} // namespace nx_usb::xhci::hid
