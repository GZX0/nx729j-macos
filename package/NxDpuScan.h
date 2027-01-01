// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 revision 9.0. One linear BGRA plane on a previously idle
// CTL1 / DMA4 / LM4 / PP4 / INTF0. Linux 6.18.66: dpu_hw_{ctl,sspp,
// intf,lm}.c and catalog/dpu_9_0_sm8550.h. No DSI or IRQ writes.
#pragma once
#include "NxDpPattern.h"
#include "NxDesktop.h"
namespace nx_dpu {
constexpr unsigned mdp=0x1000, ctl=SHENG_DPU_CTL1, dma=SHENG_DPU_DMA4, lm=SHENG_DPU_LM4,
                   pp=SHENG_DPU_PP4, intf=SHENG_DPU_INTF0, merge=SHENG_DPU_MERGE3D2;
static_assert(ctl==0x17000 && dma==0x2d000 && lm==0x49000 && pp==0x6e000 && intf==0x35000);
constexpr unsigned base=SHENG_DPU_MDSS_BASE, slot=7, address=nx_dp_mode::window(slot);
constexpr unsigned tile=16384, maxPages=2048, maxBytes=maxPages*4096;
constexpr unsigned fetch=1u<<4, border=1u<<24, underflow=1u<<24;
constexpr unsigned flush=SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_LM4 |
                         SHENG_DPU_FLUSH_INTF | SHENG_DPU_FLUSH_PERIPH | SHENG_DPU_FLUSH_CTL;
constexpr unsigned retire=SHENG_DPU_FLUSH_CTL | SHENG_DPU_FLUSH_INTF;
static_assert(address==0x2c000000 && flush==0xc0022400);
struct Info {
    unsigned revision=0,provider=0,internal=0,mux=0;
    bool same(const Info &p) const {
        return revision==p.revision && provider==p.provider && internal==p.internal && mux==p.mux;
    }
};
struct Report {
    enum Phase : unsigned { Off, Inspect, Idle, Memory, Program, Arm, Video, Done };
    Phase phase=Off;
    Info info{};
    unsigned reg=0,value=0,stores=0,mapped=0,frames=0,ticks=0,first=0,last=0;
    bool active=false,released=false,retained=false;
};
struct Storage {
    struct Record {unsigned off,old,value;} records[80]{};
    uint64_t pages[maxPages]{};
};
// Only these registers are reachable through the live page mappings.
// Exclude security attributes, global clock controls and interrupt masks.
constexpr bool writable(unsigned a) {
    switch (a) {
        case ctl+0x10: case ctl+0x14: case ctl+0x18: case ctl+0x1c: case ctl+0xc8:
        case ctl+0xf4: case ctl+0xfc: case ctl+0x110: case ctl+0x128: case ctl+0x134:
        case dma: case dma+8: case dma+12: case dma+16: case dma+0x14: case dma+0x24:
        case dma+0x30: case dma+0x34: case dma+0x38: case dma+0x48: case dma+0x60:
        case dma+0x64: case dma+0x6c: case dma+0x74: case dma+0x78: case dma+0x134:
        case dma+0x170: case dma+0x100: case dma+0x104: case dma+0x108:
        case lm: case lm+4: case lm+8: case lm+0x10: case lm+0x20: case lm+0x24:
        case pp+0xe0:
        case intf: case intf+4: case intf+8: case intf+12: case intf+0x14:
        case intf+0x1c: case intf+0x24: case intf+0x2c: case intf+0x34: case intf+0x3c:
        case intf+0x40: case intf+0x44: case intf+0x48: case intf+0x4c: case intf+0x50:
        case intf+0x60: case intf+0x64: case intf+0x68: case intf+0x90: case intf+0xa8:
        case intf+0x25c: return true;
        default: return false;
    }
}
inline bool readable(unsigned a) {
    if (a&3) return false;
    if (writable(a) || a==mdp || a==mdp+0x14 || a==intf+0xac || a==intf+0x26c ||
        a==dma+0x70 || a==merge || a==merge+4) return true;
    if (a>=0x16000 && a<0x1c000) {
        const unsigned off=a&4095;
        return off==0x30 || off==0xe4 || (off>=0xe8 && off<=0xfc) ||
               off==0x134 || (off>=0xb8 && off<=0xcc) ||
               off==0x10 || off==0x50 || off==0x80 || off==0xb0 ||
               (a>=ctl && a<ctl+0x1000 && (off<=0x10 || off==0x24 ||
                (off>=0x40 && off<=0x54) || (off>=0x70 && off<=0x84) ||
                (off>=0xa0 && off<=0xb4)));
    }
    // Other encoders' existing ping-pong bindings are read-only.
    return a==intf+0x125c || a==intf+0x225c || a==intf+0x325c;
}
inline bool templateMode(const ShengDpTiming &t) {
    nx_dp_aux::chart::Plan p{};
    return p.select(t,4) && !(t.h_active&15) && t.v_active<=1080 &&
           t.h_active*4u*t.v_active<=maxBytes;
}
// Deterministic grid in private, wired memory. Neither the phone's
// framebuffer nor a user's IOSurface is used for this qualification.
inline void render(uint32_t *dst,unsigned w,unsigned h) {
    constexpr uint32_t palette[]={0xf1f4f6,0xf4ca4f,0x31ced6,0x61c68f,
                                  0xb46fc6,0xe7514c,0x4974ea,0x172a40};
    for (unsigned y=0;y<h;++y) {
        for (unsigned x=0;x<w;++x) {
            const unsigned bar=x*8/w;
            unsigned rgb=palette[bar];
            if (y>=h*3/4) rgb=(x*255/(w-1))*0x010101;
            if (x<4 || x>=w-4 || y<4 || y>=h-4 || x==w/2 || y==h/2) rgb=0xffffff;
            *dst++=0xff000000|rgb;
        }
    }
}

template<class Bus>
class Plane {
    Bus &b;
    Storage &data;
    Report &r;
    unsigned count=0,anchor=0;
    bool external=false;
    unsigned width=0,height=0;
    nx_desk::Frame shown{};
    bool attempted=false,started=false,latched=false,opened=false,finished=false;
    bool bad(unsigned off,unsigned value=UINT32_MAX) {
        if (!r.reg) {r.reg=base+off;r.value=off==dma+0x14 ? 0 : value;}
        return false;
    }
    bool read(unsigned off,unsigned &v) {
        // INTF_FRAME_COUNT may legitimately pass through all ones.
        return (readable(off) && b.dpuOwned() && b.dpuRead(off,v) &&
                (v!=UINT32_MAX || off==intf+0xac)) || bad(off);
    }
    bool match(unsigned off,unsigned mask,unsigned expect) {
        unsigned v=0;
        return read(off,v) && ((v&mask)==expect || bad(off,v));
    }
    bool put(unsigned off,unsigned v) {
        if (!opened || !writable(off) || !b.dpuOwned()) return false;
        ++r.stores;
        return b.dpuWrite(off,v) || bad(off,v);
    }
    bool field(unsigned off,unsigned v) {
        unsigned old=0;
        if (!b.current() || !read(off,old)) return false;
        const bool tracked=external && (off==dma+0x14 || off==dma+0x24);
        if (v==old && !tracked) return true;
        if (count==sizeof data.records/sizeof *data.records) return false;
        data.records[count++]={off,old,v};
        return v==old || (put(off,v) && match(off,UINT32_MAX,v));
    }
    // Update the same two journal entries for every real presentation.
    // Retain the boot values, not a history of user surfaces.
    bool replace(unsigned off,unsigned from,unsigned to) {
        if ((off!=dma+0x14 && off!=dma+0x24) || !b.current() || !match(off,UINT32_MAX,from)) return false;
        if (from==to) return true;
        for (unsigned j=0;j<count;++j) {
            auto &s=data.records[j];
            if (s.off!=off) continue;
            if (s.value!=from) return false;
            const bool sent=put(off,to);
            unsigned v=0;
            if (!read(off,v)) return false;
            if (v==to) s.value=to;
            return (sent && v==to) || bad(off,v);
        }
        return false;
    }
    bool undo() {
        while (count) {
            const auto &saved=data.records[count-1];
            unsigned v=0;
            if (!read(saved.off,v)) return false;
            if (v!=saved.old && (v!=saved.value || !put(saved.off,saved.old) ||
                !match(saved.off,UINT32_MAX,saved.old))) return bad(saved.off,v);
            --count;
        }
        return true;
    }
    // The other five CTLs may keep driving DSI, but none may fetch DMA4,
    // reserve LM4, bind PP4 to a merge or drive this interface. Require
    // an actual internal DSI controller throughout the operation.
    bool independent(unsigned &internal) {
        if (!match(merge,UINT32_MAX,0) || !match(merge+4,UINT32_MAX,0)) return false;
        internal=0;
        for (unsigned i=0;i<6;++i) {
            if (i==1) continue;
            const unsigned other=0x16000+i*0x1000;
            unsigned active=0;
            if (!read(other+0xf4,active)) return false;
            if (active&1) return bad(other+0xf4,active);
            internal|=(active&6)<<(3*i);
            if (!match(other+0xfc,fetch,0) || !match(other+0xe4,4,0) ||
                !match(other+0x134,1,0) || !match(other+0x10,UINT32_MAX,0) ||
                !match(other+0x50,UINT32_MAX,0) || !match(other+0x80,UINT32_MAX,0) ||
                !match(other+0xb0,UINT32_MAX,0) || !match(other+0xc8,UINT32_MAX,0)) return false;
            for (unsigned k=0;k<6;++k)
                if (!match(other+0xb8+4*k,0xf0f,0)) return false;
        }
        for (unsigned i=1;i<4;++i) {
            unsigned v=0,off=intf+0x1000*i+0x25c;
            if (!read(off,v) || (v&15)==4) return bad(off,v);
        }
        return internal!=0;
    }
    bool ours() {
        unsigned flags=0;
        return b.dpuProvider()==r.info.provider && independent(flags) && flags==r.info.internal &&
            match(mdp,UINT32_MAX,r.info.revision) && match(ctl+0x30,1,0);
    }
    bool clear() {
        if (!match(ctl+0x18,UINT32_MAX,0) || !match(ctl+0x30,1,0) ||
            !match(ctl+0x134,UINT32_MAX,0)) return false;
        for (unsigned off=0xe4;off<=0xfc;off+=4)
            if (!match(ctl+off,UINT32_MAX,0)) return false;
        for (unsigned i=0;i<6;++i) {
            const unsigned k=i*4;
            if (!match(ctl+(i==5?0x24:k),UINT32_MAX,0) ||
                !match(ctl+0x40+k,UINT32_MAX,0) || !match(ctl+0x70+k,UINT32_MAX,0) ||
                !match(ctl+0xa0+k,UINT32_MAX,0) || !match(ctl+0xb8+k,UINT32_MAX,0)) return false;
        }
        return match(intf,UINT32_MAX,0) && match(intf+0x26c,1,0) && match(dma+0x70,UINT32_MAX,0);
    }
    bool prepare(const ShengDpTiming &t) {
        r.phase=Report::Memory;
        const unsigned size=t.h_active*4u*t.v_active;
        const unsigned bytes=(size+tile-1)&~(tile-1);
        if (!bytes || bytes>maxBytes || !b.current()) return false;
        auto *dst=b.dpuBuffer(bytes);
        if (!dst || (uintptr_t(dst)&(tile-1))) return false;
        memset(dst,0,bytes);
        if (!external) render(dst,t.h_active,t.v_active);
        const unsigned n=bytes/4096;
        for (unsigned j=0;j<n;++j) {
            if (!(j&255) && !b.current()) return false;
            uint64_t phys=0;
            if (!b.dpuPage(j,phys) || phys<0x80000000 || phys>=(UINT64_C(1)<<36) || (phys&4095) ||
                ((j&3) ? phys!=data.pages[j-1]+4096 : (phys&(tile-1))!=0)) return false;
            if (!(j&3)) for (unsigned k=0;k<j;k+=4) if (data.pages[k]==phys) return false;
            data.pages[j]=phys;
        }
        if (!b.dpuClean(bytes) || !b.current() || !ours() || !clear()) return false;
        attempted=true;
        if (b.dpuMap(slot,data.pages,n)!=address) {
            // A failed TLBI can leave a partial map. Never reuse these pages.
            r.retained=true;
            return false;
        }
        r.mapped=n;
        return b.current() && ours() && clear();
    }
    bool program(const ShengDpDpuPlan &p) {
        r.phase=Report::Program;
        const unsigned size=(p.height<<16)|p.width;
        // Linear BGRA, full fetch, no UBWC, solid fill, deinterlace,
        // multirect, scaling, global clock change or other source slots.
        if (!field(dma,size) || !field(dma+8,0) || !field(dma+12,size) || !field(dma+16,0) ||
            !field(dma+0x14,address) || !field(dma+0x24,p.width*4) ||
            !field(dma+0x30,0x237ff) || !field(dma+0x34,0x03020001) ||
            !field(dma+0x38,0x80000000) || !field(dma+0x48,0x87) ||
            !field(dma+0x60,0x3ffff) || !field(dma+0x64,0xfe00) || !field(dma+0x6c,0) ||
            !field(dma+0x100,0) || !field(dma+0x104,0) || !field(dma+0x108,size) ||
            !field(dma+0x134,1) || !field(dma+0x170,0)) return false;
        if (!field(lm,0) || !field(lm+4,size) || !field(lm+8,0) || !field(lm+0x10,0) ||
            !field(lm+0x24,0x00ff0000) || !field(lm+0x20,0x100) || !field(pp+0xe0,0)) return false;
        if (!ours() || !field(intf+0x25c,(r.info.mux&~15u)|4) || !field(intf+8,p.hsync_ctl) ||
            !field(intf+0xc,p.vsync_per_f0) || !field(intf+0x14,p.vsync_pw_f0) ||
            !field(intf+0x3c,p.disp_hctl) || !field(intf+0x1c,p.disp_vstart_f0) ||
            !field(intf+0x24,p.disp_vend_f0) || !field(intf+0x40,p.disp_hctl) ||
            !field(intf+0x2c,p.act_vstart_f0) || !field(intf+0x34,p.act_vend_f0) ||
            !field(intf+0x44,0) || !field(intf+0x48,0) || !field(intf+0x4c,0) ||
            !field(intf+0x50,p.pol_ctl) || !field(intf+0xa8,3) || !field(intf+4,0x60000000) ||
            // mdp_common.xml BPC8=3 on each of G,B,R. Opaque blending.
            !field(intf+0x90,0x213f) || !field(intf+0x60,0x11) ||
            !field(intf+0x64,p.disp_hctl) || !field(intf+0x68,0)) return false;
        return ours() && clear() && field(ctl+0x14,0xf0000000) &&
               field(ctl+0xf4,1) && field(ctl+0x134,1) && field(ctl+0xfc,fetch) &&
               field(ctl+0x10,border) && field(ctl+0xc8,2);
    }
    bool issue(unsigned word) {
        if (!ours() || !match(ctl+0x18,UINT32_MAX,0) ||
            !put(ctl+0x110,1) || (word==flush && !put(ctl+0x128,1))) return false;
        latched=true;
        return put(ctl+0x18,word);
    }
    bool wait(unsigned off,unsigned mask,unsigned value,bool local) {
        unsigned v=0;
        for (unsigned j=0;j<260;++j) {
            if ((!local && !b.current()) || !read(off,v)) return false;
            if ((v&mask)==value) return true;
            b.delayUs(100);
        }
        return bad(off,v);
    }
    bool begin(const ShengDpTiming &t) {
        ShengDpDpuPlan p{};
        if (r.phase!=Report::Idle || !opened || finished || !templateMode(t) ||
            !sheng_dp_dpu_plan_mode(&t,&p) || p.dual_lm || p.fetch_pipe_active!=fetch ||
            p.ctl_flush_start!=flush || p.h_total_wide*2u!=unsigned(t.h_active)+t.h_blank ||
            !nx_dp_mode::frame(p.width,p.height,address,p.width*4) ||
            !b.current() || !ours() || !clear() || !prepare(t) || !program(p)) return false;
        r.phase=Report::Arm;
        if (!b.current() || !read(intf+0xac,r.first) || !issue(flush) ||
            !b.current() || !put(ctl+0x1c,1)) return false;
        started=true;
        if (!put(intf,1) || !wait(intf+0x26c,1,1,false) ||
            !wait(ctl+0x18,UINT32_MAX,0,false) || !b.current()) return false;
        r.active=true;
        r.last=anchor=r.first;
        width=t.h_active; height=t.v_active;
        shown={slot,width*4};
        r.phase=Report::Video;
        return true;
    }
    bool output(unsigned &frame) {
        if (finished || !r.active || !b.current() || !ours() ||
            !match(ctl+0xfc,UINT32_MAX,fetch) || !match(ctl+0xf4,UINT32_MAX,1) ||
            !match(ctl+0xc8,UINT32_MAX,2) || !match(intf+0x26c,1,1) ||
            !match(intf+0x25c,UINT32_MAX,(r.info.mux&~15u)|4) || !match(mdp+0x14,underflow,0) ||
            !match(dma+0x14,UINT32_MAX,shown.address()) || !match(dma+0x24,UINT32_MAX,shown.stride) ||
            !match(dma+0x70,UINT32_MAX,0) || !read(intf+0xac,frame)) return false;
        return true;
    }
    bool advancing(unsigned tick) {
        if (tick>120 || tick!=r.ticks+1 || !output(r.last)) return false;
        if (!(tick%10)) {
            const unsigned delta=r.last-anchor;
            if (delta<3 || delta>16) return bad(intf+0xac,r.last);
            anchor=r.last;
        }
        r.frames=r.last-r.first;
        r.ticks=tick;
        return true;
    }
    bool stop() {
        // Keep the surface and all supporting clocks when quiescence
        // cannot be proved. A cable failure does not authorize DSI writes.
        if (r.stores) {
            if (!ours()) return false;
            if (started) {
                if (!put(intf,0) || !wait(intf+0x26c,1,0,true) || !match(intf,1,0)) return false;
                r.active=false;
            }
            if (!wait(ctl+0x18,UINT32_MAX,0,true) || !ours() || !undo()) return false;
            if (latched && (!issue(retire) || !wait(ctl+0x18,UINT32_MAX,0,true))) return false;
            if (!clear() || !ours() || !match(intf+0x25c,UINT32_MAX,r.info.mux)) return false;
        }
        if (attempted && (r.retained || !ours() || b.dpuMap(slot,nullptr,0)!=address)) return false;
        return b.dpuRelease();
    }
    bool drain() {
        if (!external || !r.active) return true;
        unsigned status=0;
        return ours() && read(ctl+0x18,status) && !(status&~latch) &&
               (!status || wait(ctl+0x18,UINT32_MAX,0,true));
    }
    bool finish() {
        if (finished) return r.released;
        finished=true;
        r.released=stop();
        r.retained=!r.released;
        if (r.released && r.ticks==120 && r.frames>=48 && r.frames<=110) r.phase=Report::Done;
        return r.released;
    }
public:
    Plane(Bus &io,Storage &s,Report &out,bool desktop=false):b(io),data(s),r(out),external(desktop) {}
    bool qualified() const {
        return external && !finished && r.active && r.phase==Report::Video && r.ticks==120 &&
               r.frames>=48 && r.frames<=110 && !r.reg && !r.retained;
    }
    static constexpr unsigned latch=SHENG_DPU_FLUSH_DMA4 | SHENG_DPU_FLUSH_LM4 | SHENG_DPU_FLUSH_CTL;
    bool observe(unsigned &frame,bool &busy) {
        unsigned flags=0;
        if (!qualified() || !output(frame) || !read(ctl+0x18,flags) || (flags&~latch)) return false;
        busy=flags!=0;
        return true;
    }
    bool swap(const nx_desk::Frame &f,unsigned &when) {
        bool busy=false;
        if (!f.valid(width,height) || !observe(when,busy) || busy ||
            !replace(dma+0x24,shown.stride,f.stride) ||
            !replace(dma+0x14,shown.address(),f.address()) || !ours() ||
            !match(ctl+0x18,UINT32_MAX,0) || !b.current() || !put(ctl+0x18,latch)) return false;
        shown=f;
        // Even if CTL_FLUSH clears immediately, require a later hardware
        // frame before allowing the previous IOSurface to be unmapped.
        return read(intf+0xac,when);
    }
    bool inspect(const Info *prior=nullptr) {
        if (r.phase!=Report::Off) return false;
        r.phase=Report::Inspect;
        auto &s=r.info;
        s.provider=b.dpuProvider();
        if ((s.provider&0xffffff00u)!=0x80000000 || !b.current() ||
            !read(mdp,s.revision)) return false;
        if ((s.revision>>20)!=0x900) return bad(mdp,s.revision);
        if (!read(intf+0x25c,s.mux)) return false;
        if (s.mux && s.mux!=15 && s.mux!=0xf000f) return bad(intf+0x25c,s.mux);
        if (!independent(s.internal) || !match(mdp+0x14,underflow,0) ||
            !clear() || !ours() || !b.current() || (prior && !s.same(*prior))) return false;
        r.phase=Report::Idle;
        opened=prior!=nullptr;
        return true;
    }
    nx_dp_aux::Feed feed() {
        if (!opened || finished || r.phase!=Report::Idle) return {};
        return {this,[](void *p,const ShengDpTiming &t){return static_cast<Plane *>(p)->begin(t);},
                     [](void *p,unsigned n){return static_cast<Plane *>(p)->advancing(n);},
                     [](void *p){return static_cast<Plane *>(p)->finish();},
                     [](void *p){return static_cast<Plane *>(p)->drain();}};
    }
};
} // namespace nx_dpu
