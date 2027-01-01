// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DWC3 xHC, one USB2/USB3 companion pair, one direct hub at a time.
// xHCI 1.1 sections 5-7, Linux 6.18.66 xhci-{caps,ext-caps,port}.h,
// xhci-mem.c and xhci-ring.c. No physical address goes in a USB TRB.
// The platform owner must install the restricted SID before selecting host.
#pragma once
#include "NxUsbStream.h"
#include "NxHubConfig.h"

namespace nx_usb::xhci {
constexpr unsigned aperture = 0x8000; // excludes DWC3 globals and scratch
// Reserve the whole DCBAA, then scratchpad pointer array and one ERST entry.
// Each ring has its own page, cannot cross 64 KiB, and never wraps on this probe.
constexpr unsigned dcbaa=0, scratchList=0x800, erst=0x900, inCtx=0x1000,
                   outCtx=0x2000, commands=0x3000, events=0x4000, control=0x5000,
                   buffer=0x6000, scratch=0x7000, ringSize=256;
constexpr unsigned maxScratch=(dma::kBytes-scratch)/dma::kPage;
// A parked interrupt ring, separate from both the EP0 buffer and the
// scratchpads. Only an explicitly handed-off native USB2 hub may use it.
constexpr unsigned parked=buffer+0x400, parkedSize=32;
static_assert(buffer+HubConfig::maxBytes<=parked && buffer+HubBos::maxBytes<=parked &&
              parked+16*parkedSize<=scratch &&
              (parked&63)==0, "interrupt ring");
static_assert(maxScratch==25 && scratchList+8*maxScratch<=erst && erst+16<=inCtx &&
              33*64<=outCtx-inCtx && ringSize*16==dma::kPage, "xHC layout");
constexpr uint32_t iova(unsigned offset) { return dma::kIova+offset; }

enum class Link { Usb2, Usb3 };
struct Caps {
    unsigned op=0, door=0, runtime=0, ports=0, usb2=0, usb3=0, stride=0, pads=0;
    unsigned hsSlot=0, ssSlot=0, speeds=0;
    // Bit n means the USB2 port advertises standard xHCI Speed ID n.
    unsigned usb2Speeds=0;
    unsigned port(unsigned id) const { return op+0x400+16*(id-1); }
    unsigned ir() const { return runtime+32; }
};
// One transmit/receive pair only. Never take the DP lanes for USB 3.2 x2.
constexpr unsigned mbps(unsigned id) { return id==3?480:id==4?5000:id==5?10000:0; }
inline bool singleLane(uint32_t psi, unsigned &mask) {
    const unsigned id=psi&15, exp=(psi>>4)&3, n=psi>>16, lp=(psi>>14)&3;
    if ((id!=4 && id!=5) || (psi&0xc0) || (mask&(1u<<id)) || lp>1 || (id==4 && lp) ||
        !((exp==3 && n==mbps(id)/1000) || (exp==2 && n==mbps(id)))) return false;
    mask|=1u<<id;
    return true;
}
inline bool region(unsigned offset, unsigned bytes) {
    return !(offset&3) && offset<aperture && bytes<=aperture-offset;
}
inline bool separate(unsigned a, unsigned n, unsigned b, unsigned m) {
    return a+n<=b || b+m<=a;
}

// read() is a guarded, aligned 32-bit xHC read. Never follow an unchecked
// offset or infer the USB2 protocol from the port's position in the array.
template<class Read>
bool identify(Read read, Caps &out) {
    out={};
    Caps c{};
    uint32_t base=0, hcs1=0, hcs2=0, hcc=0, db=0, rt=0;
    if (!read(0,base) || !read(4,hcs1) || !read(8,hcs2) || !read(16,hcc) ||
        !read(20,db) || !read(24,rt)) return false;
    const unsigned v=base>>16, slots=hcs1&255, intr=(hcs1>>8)&2047;
    c.op=base&255; c.ports=hcs1>>24; c.stride=(hcc&4)?64:32;
    c.pads=((hcs2>>16)&0x3e0)|((hcs2>>27)&31);
    if ((v!=0x100 && v!=0x110 && v!=0x120) || c.op<32 || (c.op&3) || !slots || !intr ||
        intr>1024 || !c.ports || c.ports>2 || c.pads>maxScratch) return false;
    const unsigned end=c.op+0x400+16*c.ports, dbLen=4*(slots+1), rtLen=32*(intr+1);
    if (db<end || rt<end || (rt&31) || !region(db,dbLen) || !region(rt,rtLen) ||
        !separate(db,dbLen,rt,rtLen)) return false;
    c.door=db; c.runtime=rt;
    auto ext=[&](unsigned off, unsigned bytes) {
        return off>=32 && region(off,bytes) && (off+bytes<=c.op || off>=end) &&
               separate(off,bytes,db,dbLen) && separate(off,bytes,rt,rtLen);
    };
    unsigned pos=(hcc>>16)*4, covered=0;
    for (unsigned n=0; pos && n<32; ++n) {
        uint32_t id=0;
        if (!ext(pos,4) || !read(pos,id) || !id || id==UINT32_MAX) return false;
        const unsigned next=((id>>8)&255)*4;
        if ((id&255)==1) return false; // no BIOS ownership handoff
        if ((id&255)==2) {
            uint32_t name=0, ports=0, slot=0;
            if (!ext(pos,16) || (next && next<16) || !read(pos+4,name) ||
                !read(pos+8,ports) || !read(pos+12,slot) || name!=0x20425355) return false;
            const unsigned port=ports&255, count=(ports>>8)&255, major=id>>24, psi=ports>>28;
            const unsigned bytes=16+4*psi;
            if (!ext(pos,bytes) || (next && next<bytes) || !port || port>c.ports ||
                count!=1 || (covered&(1u<<(port-1))) || (major!=2 && major!=3)) return false;
            covered|=1u<<(port-1);
            if (major==2) {
                if (c.usb2) return false;
                // USB2 default IDs apply only when the PSI table is absent.
                // Never treat an unrecognised local ID as low/full speed.
                c.usb2Speeds=psi?0u:14u;
                for (unsigned i=0;i<psi;++i) {
                    uint32_t speed=0;
                    if (!read(pos+16+4*i,speed) || !speed || speed==UINT32_MAX) return false;
                    const unsigned sid=speed&15;
                    if (sid>=1 && sid<=3) {
                        const unsigned expected=sid==1?0x000c0021u:
                            sid==2?0x05dc0012u:0x01e00023u;
                        if ((c.usb2Speeds&(1u<<sid)) || (speed&0xffff00ffu)!=expected) return false;
                        c.usb2Speeds|=1u<<sid;
                    }
                }
                if (!(c.usb2Speeds&8)) return false;
                c.usb2=port;
                c.hsSlot=slot&31;
            } else {
                if (c.usb3) return false;
                c.usb3=port;
                c.ssSlot=slot&31;
                unsigned minor=(id>>16)&255;
                if (minor && minor<16) minor<<=4; // 3.01 -> 3.10 as in xhci-mem.c
                if (minor!=0 && minor!=0x10 && minor!=0x20) return false;
                if (!psi) c.speeds=(1u<<4)|(minor?1u<<5:0);
                for (unsigned i=0;i<psi;++i) {
                    uint32_t speed=0;
                    if (!read(pos+16+4*i,speed)) return false;
                    if ((speed&15)==4 || (speed&15)==5) {
                        if (!singleLane(speed,c.speeds)) return false;
                    } else if (speed==UINT32_MAX || (speed&15)<6) return false;
                }
                if (!(c.speeds&(1u<<4))) return false;
            }
        }
        pos=next?pos+next:0;
    }
    if (pos || !c.usb2 || covered!=(1u<<c.ports)-1) return false;
    out=c;
    return true;
}

// All offsets supplied by this driver are constants or bounded indices,
// never pointers taken from controller completions. The caller provides
// coherent CPU mappings and a full DMA barrier in both directions.
struct Area {
    volatile uint8_t *p;
    void put(unsigned off, uint32_t v) {
        for (unsigned i=0;i<4;++i) p[off+i]=uint8_t(v>>(i*8));
    }
    uint32_t get(unsigned off) const {
        uint32_t v=0;
        for (unsigned i=0;i<4;++i) v|=uint32_t(p[off+i])<<(i*8);
        return v;
    }
    void trb(unsigned off, uint32_t lo, uint32_t hi, uint32_t size, uint32_t ctrl) {
        put(off,lo); put(off+4,hi); put(off+8,size); put(off+12,ctrl);
    }
    void init(const Caps &c) {
        for (unsigned i=0;i<dma::kBytes;++i) p[i]=0;
        if (c.pads) put(dcbaa,iova(scratchList));
        for (unsigned i=0;i<c.pads;++i) put(scratchList+8*i,iova(scratch+i*dma::kPage));
        put(dcbaa+8,iova(outCtx));
        put(erst,iova(events)); put(erst+8,ringSize);
        trb(commands+16*(ringSize-1),iova(commands),0,0,(6u<<10)|3);
        trb(control+16*(ringSize-1),iova(control),0,0,(6u<<10)|3);
    }
    // No TT. Negotiate the real port speed before preparing EP0.
    void address(const Caps &c, unsigned port, unsigned speed,bool afterBos=false) {
        const unsigned slot=inCtx+c.stride, ep=slot+c.stride;
        put(inCtx+4,3);
        put(slot,(1u<<27)|(speed<<20));
        put(slot+4,port<<16);
        // For a directly attached LS/FS function start at 8 bytes and
        // evaluate EP0 after the first eight descriptor bytes (USB 2 §9.6.1).
        put(ep+4,((speed<=2?8u:speed==3?64u:512u)<<16)|(4u<<3)|(3u<<1));
        // The SS companion consumed five complete GET_DESCRIPTOR TDs.
        // An old status event must never complete the new EP0 transfer.
        put(ep+8,iova(afterBos ? setup(5) : control)|1);
        put(ep+16,8);
    }
    bool addressed(const Caps &c, unsigned port, unsigned speed) const {
        const unsigned state=get(outCtx+12), addr=state&255;
        return (state>>27)==2 && addr && addr<=127 && (get(outCtx+c.stride)&7)==1 &&
               ((get(outCtx+4)>>16)&255)==port && ((get(outCtx)>>20)&15)==speed;
    }
    static unsigned dci(const HubConfig &cfg) { return 2*(cfg.endpoint&15)+1; }
    // xHCI 1.1 4.6.6 and 6.2.3. Configure only the default interface's
    // interrupt-IN endpoint. No hub context or downstream slots. The
    // alternate multi-TT setting must never be selected by this survey.
    bool interrupt(const Caps &c,unsigned port,unsigned speed,const HubConfig &cfg) {
        if ((c.stride!=32 && c.stride!=64) || !port || port>c.ports ||
            cfg.endpoint<0x81 || cfg.endpoint>0x8f || !cfg.interval || cfg.interval>16 ||
            !cfg.payload || cfg.payload>cfg.packet || cfg.packet>1024 || !mbps(speed) ||
            !addressed(c,port,speed)) return false;
        const unsigned id=dci(cfg), slot=inCtx+c.stride, ep=slot+id*c.stride;
        for (unsigned i=0;i<33*c.stride;i+=4) put(inCtx+i,0);
        put(inCtx+4,1u|(1u<<id));
        put(slot,(id<<27)|(speed<<20));
        put(slot+4,port<<16);
        put(ep,(cfg.interval-1)<<16);
        put(ep+4,(cfg.packet<<16)|(7u<<3)|(3u<<1));
        put(ep+8,iova(parked)|1);
        put(ep+16,(cfg.payload<<16)|cfg.payload);
        trb(parked+16*(parkedSize-1),iova(parked),0,0,(6u<<10)|3);
        return true;
    }
    bool configured(const Caps &c,unsigned port,unsigned speed,const HubConfig &cfg,unsigned addr) const {
        const unsigned id=dci(cfg), ep=outCtx+id*c.stride;
        return (get(outCtx+12)&0xf80000ff)==((3u<<27)|addr) &&
               ((get(outCtx+4)>>16)&255)==port && ((get(outCtx)>>20)&15)==speed &&
               (get(outCtx)>>27)==id && (get(outCtx+c.stride)&7)==1 &&
               (get(ep)&0xffffff07)==(((cfg.interval-1)<<16)|1u) &&
               (get(ep+4)&0xffffff38)==((cfg.packet<<16)|(7u<<3)) &&
               get(ep+8)==(iova(parked)|1u) && !get(ep+12) &&
               (get(ep+16)>>16)==cfg.payload;
    }
    // Fixed request grammar for the explicit external-power survey. The two
    // allowed OUT requests set the approved configuration or undo it. No
    // class OUT, CLEAR_FEATURE, port power, reset, indicator or hub depth.
    enum class Query { Active, Power, Enable, Release, Hub, Status, Port, Bos };
    bool query(unsigned &off,Query q,unsigned arg,unsigned bytes,unsigned speed) {
        if (!mbps(speed) || off<setup(3) || off>control+16*(ringSize-4) || (off&15)) return false;
        uint32_t req=0, index=0;
        switch (q) {
            case Query::Active:
                if (bytes!=1 || arg) return false;
                req=0x880; break;
            case Query::Power:
                if (bytes!=2 || arg) return false;
                req=0x80; break;
            case Query::Bos:
                if (speed==3 || arg || (bytes!=HubBos::headerBytes &&
                    (bytes<15 || bytes>HubBos::maxBytes))) return false;
                req=0x0f000680; break;
            case Query::Enable: case Query::Release:
                if (bytes || (q==Query::Enable ? !arg || arg>255 : arg!=0)) return false;
                req=0x900|(arg<<16); break;
            case Query::Hub:
                if (arg || (speed==3 ? (bytes<9 || bytes>HubDetails::maxBytes || !(bytes&1)) :
                                        bytes!=12)) return false;
                req=speed==3?0x290006a0:0x2a0006a0; break;
            case Query::Status: case Query::Port:
                if (bytes!=4 || (q==Query::Status ? arg!=0 : !arg || arg>(speed==3?31u:15u))) return false;
                req=q==Query::Status?0xa0:0xa3;
                index=arg; break;
            default: return false;
        }
        const unsigned clear=q==Query::Bos?HubBos::maxBytes:HubDetails::maxBytes;
        for (unsigned i=0;i<clear;++i) p[buffer+i]=0;
        trb(off,req,index|(bytes<<16),8,(2u<<10)|64|(bytes?3u<<16:0));
        if (bytes) trb(off+16,iova(buffer),0,bytes,(3u<<10)|(1u<<16)|5);
        trb(off+(bytes?32:16),0,0,0,(4u<<10)|33|(bytes?0:1u<<16));
        off+=bytes?48:32;
        return true;
    }
    // Standard GET_DESCRIPTOR, index zero only. Every request fits one
    // EP0 packet and gets its own three TRBs. A late completion for the
    // preceding transfer must not match this status stage.
    static unsigned setup(unsigned index) { return control+48*index; }
    bool request(unsigned index,unsigned bytes,bool afterBos=false) {
        if (index>2 || (index==0 ? bytes!=18 : index==1 ? bytes!=9 :
            (bytes!=25 && bytes!=31 && bytes!=HubConfig::maxBytes))) return false;
        const unsigned off=setup((afterBos?5:0)+index);
        for (unsigned i=0;i<HubConfig::maxBytes;++i) p[buffer+i]=0;
        // Leave setup C clear until both following stages are visible.
        trb(off,index?0x02000680:0x01000680,bytes<<16,8,(2u<<10)|(3u<<16)|64);
        trb(off+16,iova(buffer),0,bytes,(3u<<10)|(1u<<16)|5);
        trb(off+32,0,0,0,(4u<<10)|33);
        return true;
    }
    bool device(unsigned speed,bool &hub,unsigned &protocol) const {
        hub=false;
        protocol=0;
        const uint32_t first=get(buffer), info=get(buffer+4);
        const unsigned bcd=first>>16, configs=p[buffer+17];
        if ((first&65535)!=0x0112 || !configs) return false;
        if ((info&255)!=9) return true; // no further requests to a non-hub
        if ((info&65535)!=9 || configs!=1) return false;
        protocol=(info>>16)&255;
        if (speed==3) hub=(bcd==0x0200 || bcd==0x0201 || bcd==0x0210) &&
                            protocol<=2 && (info>>24)==64;
        else hub=(speed==4 || speed==5) && (bcd==0x0300 || bcd==0x0310 || bcd==0x0320) &&
                  (speed!=5 || bcd>=0x0310) && protocol==3 && (info>>24)==9;
        return hub;
    }
};
} // namespace nx_usb::xhci
