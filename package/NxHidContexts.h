// SPDX-License-Identifier: BSD-2-Clause-Patent
// xHCI 1.1 4.6.5-7, 6.2.2-3. See Linux 6.18.66 xhci.c
// (xhci_update_hub_device, xhci_check_ep0_maxpacket) and xhci-mem.c.
#pragma once
#include "NxXhci.h"
#include "NxHubHid.h"

namespace nx_usb::xhci::hid {
// One serialized owner, HS hub in slot 1 plus at most one self-powered
// HS downstream hub. Both use alternate 0 and single TT. The caller initializes the rings, serializes use of inCtx,
// provides DMA barriers and retires a DCBAA entry only after Disable Slot.
// All addresses below are offsets from the same existing 128 KiB aperture.
class Contexts {
    Area a;
    Caps c;
    static constexpr unsigned first=0x18000, step=0x2000, hubBit=1u<<26;
    static constexpr bool valid(unsigned slot) { return slot>=2 && slot<=5; }
    static constexpr bool tt(unsigned bits) { return bits && bits<=32 && !(bits%8); }
    // One route nibble per physical hop. A full/low-speed function uses
    // the nearest HS hub's slot and port, never the root socket number.
    unsigned forkSlot=0,forkPort=0,forkPorts=0,forkBits=0,forkAddress=0;
    HubConfig forkCfg{};
    // Running endpoints may cache their dequeue pointer in the xHC.
    // The output context is not a completion record (xHCI 4.6.9).
    // Accept only cursors already reached by this owner's producer,
    // including DCS and the closing Link. Never dereference this value.
    static_assert(parkedSize==32);
    struct Progress {
        unsigned next=0;
        uint32_t published[2]={0u,1u};
        bool accepts(unsigned base,unsigned cursor) const {
            const auto offset=cursor-iova(base);
            return !(offset&14u) && offset<parkedSize*16 &&
                   (published[offset&1u]&(1u<<(offset>>4)));
        }
        bool queued(unsigned base,unsigned ptr,unsigned cycle) {
            if (cycle>1 || (ptr&15) || ptr<base || ptr>=base+16*(parkedSize-1) ||
                (iova(ptr)|cycle)!=(next?next:(iova(base)|1u))) return false;
            const bool wrap=ptr==base+16*(parkedSize-2);
            published[cycle]|=1u<<(((ptr-base)>>4)+1);
            if (wrap) published[cycle^1u]|=1u;
            next=wrap?(iova(base)|(cycle^1u)):(iova(ptr+16)|cycle);
            return true;
        }
    } rootProgress{},branchProgress{};
    unsigned translator(unsigned route,unsigned speed) const {
        if (speed==High) return 0;
        return route>15 ? forkSlot|((route>>4)<<8) : 1u|(route<<8);
    }
    static constexpr unsigned dci(const Endpoint &e) { return 2*(e.address&15)+1; }
    static unsigned exponent(unsigned speed,unsigned interval) {
        if (speed==High) return interval-1;
        // FS/LS bInterval counts frames; round down to a power of two
        // and express in microframes (eight per frame).
        unsigned n=3;
        while ((interval>>=1)!=0) ++n;
        return n;
    }
    static bool endpoints(unsigned speed,const Endpoint *eps,unsigned count,
                          unsigned &last,unsigned &flags,const Endpoint *lamp=nullptr) {
        if (!eps || !count || count>2) return false;
        last=1; flags=1;
        for (unsigned i=0;i<count;++i) {
            const auto &e=eps[i];
            if (e.interface>=8 || (e.protocol!=Keyboard && e.protocol!=Mouse) ||
                e.address<0x81 || e.address>0x8f || e.packet<(e.protocol==Keyboard?8u:3u) ||
                e.packet>(speed==Low?8u:64u) || !e.interval ||
                e.interval>(speed==High?16u:255u) ||
                (i && (e.interface==eps[0].interface || e.protocol==eps[0].protocol ||
                       e.address==eps[0].address))) return false;
            const unsigned id=dci(e);
            if (id>last) last=id;
            flags|=1u<<id;
        }
        if (lamp) {
            if (lamp->protocol!=Keyboard || !lamp->address || lamp->address>15 ||
                !lamp->packet || lamp->packet>(speed==Low?8u:64u) ||
                !lamp->interval || lamp->interval>(speed==High?16u:255u)) return false;
            unsigned j=0;
            while (j<count && (eps[j].interface!=lamp->interface || eps[j].protocol!=Keyboard)) ++j;
            if (j==count || lamp->reportBytes!=eps[j].reportBytes) return false;
            const unsigned out=2*lamp->address;
            flags|=1u<<out;
            if (last<out) last=out;
        }
        return true;
    }
    void clear(unsigned base,unsigned size) {
        for (unsigned i=0;i<size;i+=4) a.put(base+i,0);
    }
    void begin(unsigned flags) {
        clear(inCtx,33*c.stride);
        a.put(inCtx+4,flags);
    }
    bool layout(unsigned root) const {
        if (!a.p || (c.stride!=32 && c.stride!=64) || c.pads>17 || !root ||
            root!=c.usb2 || root>c.ports || c.ports>2 ||
            a.get(dcbaa+8)!=iova(outCtx) || a.get(dcbaa+12)) return false;
        for (unsigned i=2;i<=5;++i) {
            const unsigned lo=a.get(dcbaa+8*i);
            if ((lo && lo!=iova(child(i))) || a.get(dcbaa+8*i+4)) return false;
        }
        return true;
    }
    bool state(unsigned base,unsigned expected) const {
        const unsigned word=a.get(base+12),addr=word&255;
        return (word>>27)==expected && addr && addr<=127;
    }
    bool parent(unsigned root,unsigned ports,unsigned bits,bool enabled) const {
        if (!layout(root) || !ports || ports>15 || !tt(bits) || !state(outCtx,3)) return false;
        const unsigned info=a.get(outCtx),id=info>>27;
        if (id<3 || !(id&1) || (info&0x7ffffffu)!=((High<<20)|(enabled?hubBit:0u)) ||
            a.get(outCtx+4)!=((root<<16)|(enabled?ports<<24:0u)) ||
            a.get(outCtx+8)!=(enabled?(bits/8-1)<<16:0u) ||
            (a.get(outCtx+c.stride)&7)!=1) return false;
        const unsigned ep=outCtx+c.stride*id;
        const unsigned cursor=a.get(ep+8);
        return (a.get(ep)&7)==1 && (a.get(ep+4)&0x38)==(7u<<3) &&
               rootProgress.accepts(parked,cursor) &&
               !a.get(ep+12);
    }
    bool branchState(bool marked) const {
        if (!valid(forkSlot) || !layout(c.usb2) || !a.get(dcbaa+8*forkSlot) ||
            !forkPort || forkPort>(a.get(outCtx+4)>>24) ||
            !hubConfigured(c.usb2,a.get(outCtx+4)>>24,8*(1+((a.get(outCtx+8)>>16)&3))))
            return false;
        const auto base=child(forkSlot),last=Area::dci(forkCfg);
        const auto ep0=base+c.stride,ep=base+c.stride*last;
        const auto deq=a.get(ep0+8);
        return state(base,3) && (a.get(base+12)&255)==forkAddress &&
            a.get(base)==((last<<27)|(marked?hubBit:0u)|(High<<20)|forkPort) &&
            a.get(base+4)==((c.usb2<<16)|(marked?forkPorts<<24:0u)) &&
            a.get(base+8)==(marked?(forkBits/8-1)<<16:0u) &&
            (a.get(ep0)&7)==1 && (a.get(ep0+4)&0xffffff38)==((64u<<16)|(4u<<3)) &&
            !a.get(ep0+12) && !(deq&14) && deq-iova(ring(forkSlot,0))<0x200 &&
            (a.get(ep)&0xffffff07)==(((forkCfg.interval-1)<<16)|1u) &&
            (a.get(ep+4)&0xffffff38)==((forkCfg.packet<<16)|(7u<<3)) &&
            branchProgress.accepts(ring(forkSlot,1),a.get(ep+8)) && !a.get(ep+12) &&
            (a.get(ep+16)>>16)==forkCfg.payload;
    }
    bool routeValid(unsigned slot,unsigned route,unsigned ports) const {
        if (!(route&15) || (route&15)>ports) return false;
        if (route<=15) return !forkSlot || route!=forkPort;
        return forkSlot && slot!=forkSlot && (route&15)==forkPort &&
               (route>>4)<=forkPorts && tt(forkBits) && branchState(true);
    }
    // Never dereference a controller-supplied pointer. EP0 may have moved
    // since Address Device; only accept this slot's TRBs and the DCS bit.
    bool device(unsigned slot,unsigned expected,unsigned last,unsigned &port,
                unsigned &speed,unsigned &dequeue) const {
        if (!valid(slot) || !layout(c.usb2) || !a.get(dcbaa+8*slot)) return false;
        const unsigned ports=a.get(outCtx+4)>>24,bits=8*(1+((a.get(outCtx+8)>>16)&3));
        if (!hubConfigured(c.usb2,ports,bits)) return false;
        const unsigned base=child(slot),info=a.get(base),ep=base+c.stride;
        port=info&0xfffff; speed=(info>>20)&15;
        if (!state(base,expected) || !routeValid(slot,port,ports) || speed<Full || speed>High ||
            info!=((last<<27)|(speed<<20)|port) || a.get(base+4)!=(c.usb2<<16) ||
            a.get(base+8)!=translator(port,speed)) return false;
        const unsigned cfg=a.get(ep+4);
        dequeue=a.get(ep+8);
        return (a.get(ep)&7)==1 && (cfg&0xff38)==(4u<<3) && Device::packet(speed,cfg>>16) &&
               !a.get(ep+12) && !(dequeue&14) && dequeue-iova(ring(slot,0))<0x200;
    }
public:
    static_assert(scratch+17*dma::kPage==first && first+4*step==dma::kBytes &&
                  32*64==0x800 && Device::maxBytes<=0x200, "HID DMA layout");
    Contexts(Area area,Caps caps) : a(area),c(caps) {}
    // Invalid indices produce an out-of-aperture sentinel, never slot 1.
    static constexpr unsigned child(unsigned slot) {
        return valid(slot)?first+step*(slot-2):dma::kBytes;
    }
    static constexpr unsigned ring(unsigned slot,unsigned index) {
        return valid(slot) && index<=2 ? child(slot)+0x1000+index*0x200 : dma::kBytes;
    }
    static constexpr unsigned data(unsigned slot) {
        return valid(slot)?child(slot)+0x1600:dma::kBytes;
    }
    static constexpr unsigned input(unsigned slot,unsigned index) {
        return valid(slot) && index<2 ? child(slot)+0x1800+index*64 : dma::kBytes;
    }
    // Separate from both keyboard/mouse IN buffers and the 1024-byte
    // branch bitmap reservation. The only permitted OUT TD is one byte.
    static constexpr unsigned indicatorRing(unsigned slot) {
        return valid(slot)?child(slot)+0x1c00:dma::kBytes;
    }
    static constexpr unsigned indicatorByte(unsigned slot) {
        return valid(slot)?child(slot)+0x1e00:dma::kBytes;
    }
    static_assert(0x1800+1024<=0x1c00 && 0x1c00+16*32<=0x1e00 && 0x1e00+64<=step);
    // Configure Endpoint, slot context only. Keep the parked interrupt
    // endpoint and the root control ring active and unchanged.
    bool hub(unsigned root,unsigned ports,unsigned bits) {
        if (!parent(root,ports,bits,false)) return false;
        const unsigned ctx=inCtx+c.stride;
        begin(1);
        a.put(ctx,a.get(outCtx)|hubBit);
        a.put(ctx+4,(root<<16)|(ports<<24));
        a.put(ctx+8,(bits/8-1)<<16);
        return true;
    }
    bool statusQueued(unsigned ptr,unsigned cycle) {
        return rootProgress.queued(parked,ptr,cycle);
    }
    bool branchQueued(unsigned slot,unsigned ptr,unsigned cycle) {
        return slot==forkSlot && branchConfigured() &&
               branchProgress.queued(ring(slot,1),ptr,cycle);
    }
    bool hubConfigured(unsigned root,unsigned ports,unsigned bits) const {
        return parent(root,ports,bits,true);
    }
    bool address(unsigned slot,unsigned root,unsigned port,unsigned speed,unsigned bits) {
        if (!valid(slot) || !layout(root) || !port || speed<Full || speed>High ||
            a.get(dcbaa+slot*8)) return false;
        const unsigned ports=a.get(outCtx+4)>>24;
        if (!routeValid(slot,port,ports) || !hubConfigured(root,ports,port>15 ?
            8*(1+((a.get(outCtx+8)>>16)&3)) : bits) || (port>15 && bits!=forkBits)) return false;
        for (unsigned i=2;i<=5;++i)
            if (a.get(dcbaa+8*i) && (a.get(child(i))&0xfffff)==port) return false;
        const unsigned ctx=inCtx+c.stride,ep=ctx+c.stride,mps=speed==High?64:8;
        begin(3);
        a.put(ctx,(1u<<27)|(speed<<20)|port);
        a.put(ctx+4,root<<16);
        a.put(ctx+8,translator(port,speed));
        a.put(ep+4,(mps<<16)|(4u<<3)|(3u<<1));
        a.put(ep+8,iova(ring(slot,0))|1);
        a.put(ep+16,8);
        clear(child(slot),32*c.stride);
        a.put(dcbaa+slot*8,iova(child(slot)));
        return true;
    }
    bool addressed(unsigned slot,unsigned root,unsigned port,unsigned speed) const {
        unsigned route,rate,deq;
        return root==c.usb2 && device(slot,2,1,route,rate,deq) && route==port && rate==speed;
    }
    // Only IOUSBHostFamily may use the branch interrupt endpoint.
    // The boot-HID worker keeps this ring parked and polls EP0.
    bool prepareBranch(unsigned slot,unsigned upstream,const HubConfig &cfg) {
        unsigned port,speed,deq;
        if (forkSlot || !upstream || upstream>15 || !device(slot,2,1,port,speed,deq) ||
            port!=upstream || speed!=High || !cfg.selfPowered || cfg.maxMa>100 ||
            !cfg.number || cfg.number>255 || (cfg.protocol!=1 && cfg.protocol!=2) ||
            cfg.endpoint<0x81 || cfg.endpoint>0x8f || !cfg.packet || cfg.packet>1024 ||
            cfg.payload!=cfg.packet || !cfg.interval || cfg.interval>16) return false;
        forkSlot=slot; forkPort=port; forkAddress=a.get(child(slot)+12)&255; forkCfg=cfg;
        const unsigned id=Area::dci(cfg),ctx=inCtx+c.stride,ep=ctx+id*c.stride;
        begin(1u|(1u<<id));
        a.put(ctx,(id<<27)|(High<<20)|port);
        a.put(ctx+4,c.usb2<<16);
        a.put(ep,(cfg.interval-1)<<16);
        a.put(ep+4,(cfg.packet<<16)|(7u<<3)|(3u<<1));
        a.put(ep+8,iova(ring(slot,1))|1);
        a.put(ep+16,(cfg.payload<<16)|cfg.payload);
        a.trb(ring(slot,1)+31*16,iova(ring(slot,1)),0,0,(6u<<10)|3);
        return true;
    }
    bool branchParked() const { return !forkPorts && branchState(false); }
    bool markBranch(unsigned slot,unsigned ports,unsigned bits) {
        if (slot!=forkSlot || !ports || ports>15 || !tt(bits) ||
            forkCfg.payload<1u+ports/8 || !branchParked()) return false;
        forkPorts=ports; forkBits=bits;
        const unsigned ctx=inCtx+c.stride;
        begin(1u);
        a.put(ctx,a.get(child(slot))|hubBit);
        a.put(ctx+4,(c.usb2<<16)|(ports<<24));
        a.put(ctx+8,(bits/8-1)<<16);
        return true;
    }
    bool branchConfigured() const { return forkPorts && branchState(true); }
    bool forgetBranch(unsigned slot) {
        if (!valid(slot) || slot!=forkSlot || a.get(dcbaa+8*slot) || a.get(dcbaa+8*slot+4))
            return false;
        forkSlot=forkPort=forkPorts=forkBits=forkAddress=0;
        forkCfg={}; branchProgress={};
        return true;
    }
    // Evaluate Context, EP0 only. Rebuild clean input fields, dropping the
    // output endpoint state and retaining the validated dequeue position.
    bool packet(unsigned slot,unsigned mps) {
        unsigned port,speed,deq;
        if (!device(slot,2,1,port,speed,deq) || !Device::packet(speed,mps)) return false;
        const unsigned ep=inCtx+2*c.stride;
        begin(2);
        a.put(ep+4,(mps<<16)|(4u<<3)|(3u<<1));
        a.put(ep+8,deq);
        a.put(ep+16,8);
        return true;
    }
private:
    // Slot 1 is either the HS parent or the only device. In the latter
    // case there is no TT, no route string and no pending downstream slot.
    // Never derive a DMA pointer from the reported device address.
    bool direct(unsigned speed,unsigned expected,unsigned last,unsigned &deq) const {
        if (!layout(c.usb2) || (speed!=Low && speed!=Full) ||
            !(c.usb2Speeds&(1u<<speed)) || !state(outCtx,expected) ||
            a.get(outCtx)!=((last<<27)|(speed<<20)) || a.get(outCtx+4)!=(c.usb2<<16) ||
            a.get(outCtx+8)) return false;
        for (unsigned s=2;s<=5;++s) if (a.get(dcbaa+8*s)) return false;
        const unsigned ep=outCtx+c.stride,cfg=a.get(ep+4);
        deq=a.get(ep+8);
        return (a.get(ep)&7)==1 && (cfg&0xff38)==(4u<<3) && Device::packet(speed,cfg>>16) &&
               !a.get(ep+12) && !(deq&14) && deq-iova(control)<ringSize*16;
    }
    // For a root function only the unused slot-2 interrupt rings and
    // packet buffers are borrowed. DCBAA[2] remains zero throughout.
    bool add(unsigned slot,unsigned port,unsigned speed,const Endpoint *eps,unsigned count,
             const Endpoint *lamp=nullptr) {
        unsigned last,flags;
        if (!endpoints(speed,eps,count,last,flags,lamp) || (lamp && !port)) return false;
        const unsigned ctx=inCtx+c.stride;
        begin(flags);
        a.put(ctx,(last<<27)|(speed<<20)|port);
        a.put(ctx+4,c.usb2<<16);
        a.put(ctx+8,port?translator(port,speed):0);
        for (unsigned i=0;i<count;++i) {
            const auto &e=eps[i];
            const unsigned ep=ctx+dci(e)*c.stride;
            a.put(ep,exponent(speed,e.interval)<<16);
            a.put(ep+4,(e.packet<<16)|(7u<<3)|(3u<<1));
            a.put(ep+8,iova(ring(slot,i+1))|1);
            a.put(ep+16,(e.packet<<16)|e.packet);
        }
        if (lamp) {
            const auto ep=ctx+2*lamp->address*c.stride,base=indicatorRing(slot);
            a.put(ep,exponent(speed,lamp->interval)<<16);
            a.put(ep+4,(lamp->packet<<16)|(3u<<3)|(3u<<1));
            a.put(ep+8,iova(base)|1);
            a.put(ep+16,(lamp->packet<<16)|1u);
            a.trb(base+31*16,iova(base),0,0,(6u<<10)|3);
        }
        return true;
    }
    // Check immediately after Configure Endpoint, before any IRQ doorbell.
    bool checked(unsigned base,unsigned slot,unsigned speed,const Endpoint *eps,unsigned count,
                 const Endpoint *lamp=nullptr) const {
        if (lamp) {
            const auto ep=base+2*lamp->address*c.stride;
            if ((a.get(ep)&0xffffff07)!=((exponent(speed,lamp->interval)<<16)|1u) ||
                (a.get(ep+4)&0xffffff38)!=((lamp->packet<<16)|(3u<<3)) ||
                a.get(ep+8)!=(iova(indicatorRing(slot))|1u) || a.get(ep+12) ||
                (a.get(ep+16)>>16)!=lamp->packet) return false;
        }
        for (unsigned i=0;i<count;++i) {
            const auto &e=eps[i];
            const unsigned ep=base+dci(e)*c.stride;
            if ((a.get(ep)&0xffffff07)!=((exponent(speed,e.interval)<<16)|1u) ||
                (a.get(ep+4)&0xffffff38)!=((e.packet<<16)|(7u<<3)) ||
                a.get(ep+8)!=(iova(ring(slot,i+1))|1) || a.get(ep+12) ||
                (a.get(ep+16)>>16)!=e.packet) return false;
        }
        return true;
    }
public:
    bool configure(unsigned slot,const Endpoint *eps,unsigned count,const Endpoint *lamp=nullptr) {
        unsigned port,speed,deq;
        return device(slot,2,1,port,speed,deq) && add(slot,port,speed,eps,count,lamp);
    }
    bool configured(unsigned slot,const Endpoint *eps,unsigned count,const Endpoint *lamp=nullptr) const {
        unsigned port,speed,deq,last,flags;
        return valid(slot) && layout(c.usb2) &&
            endpoints((a.get(child(slot))>>20)&15,eps,count,last,flags,lamp) &&
            device(slot,3,last,port,speed,deq) && checked(child(slot),slot,speed,eps,count,lamp);
    }
    bool rootAddressed(unsigned speed,unsigned mps) const {
        unsigned deq;
        return direct(speed,2,1,deq) && (a.get(outCtx+c.stride+4)>>16)==mps;
    }
    bool rootPacket(unsigned mps) {
        unsigned deq;
        if (!direct(Full,2,1,deq) || !Device::packet(Full,mps) ||
            (a.get(outCtx+c.stride+4)>>16)!=8) return false;
        const unsigned ep=inCtx+2*c.stride;
        begin(2);
        a.put(ep+4,(mps<<16)|(4u<<3)|(3u<<1));
        a.put(ep+8,deq);
        a.put(ep+16,8);
        return true;
    }
    bool rootConfigure(unsigned speed,const Endpoint *eps,unsigned count) {
        unsigned deq;
        return direct(speed,2,1,deq) && add(2,0,speed,eps,count);
    }
    bool rootConfigured(unsigned speed,const Endpoint *eps,unsigned count) const {
        unsigned deq,last,flags;
        return endpoints(speed,eps,count,last,flags) && direct(speed,3,last,deq) &&
               checked(outCtx,2,speed,eps,count);
    }
};
} // namespace nx_usb::xhci::hid
