// SPDX-License-Identifier: BSD-2-Clause-Patent
// DPTX0 P0 setup. Linux v6.18.66 msm/dp/dp_panel.c, dp_ctrl.c,
// dispcc-sm8550.c and clk-rcg2.c. The default source is the internal
// checkerboard. A separate board-owned feed can supply real pixels.
#pragma once
#include "NxDpTx.h"
#include "NxDeskInput.h"
namespace nx_dp_aux {
namespace chart {
constexpr unsigned pixel=rbr::gc+0x818c, branch=rbr::gc+0x8050;
constexpr unsigned irq2=dp+0x24, p0=dp+SHENG_DP_P0_OFF, lnk=rbr::link;
constexpr unsigned video=1, idle=8, frame=64, events=video|idle|frame;
static_assert(p0==0xae91000 && branch==0xaf08050 && pixel==0xaf0818c);
inline bool allowed(unsigned pa) {
    if (pa&3) return false;
    if (pa>=pixel && pa<=pixel+16) return true;
    if (pa>=p0+0x10 && pa<=p0+0x50) return true;
    switch (pa) {
        case p0: case p0+0x58: case p0+0x60: case p0+0x64: case p0+0x88:
        case branch: case irq2: case lnk+0x10: case lnk+0x18: case lnk+0x1c:
        case lnk+0x20: case lnk+0x24: case lnk+0x28: case lnk+0x30:
        case lnk+0x34: case lnk+0x4c: return true;
    }
    return false;
}
struct Plan {
    unsigned m,n,d,mvid,nvid,ht,vt,hstart,vstart,sync,active,tu,valid,valid2;
    unsigned endX,startY,endY;
    bool select(const ShengDpTiming &t,unsigned lanes=4,unsigned rate=162000) {
        *this={};
        const auto h=unsigned(t.h_active)+t.h_blank, v=unsigned(t.v_active)+t.v_blank;
        if (!rate || rate!=nx_dp_mode::streamRate(t,lanes) || t.h_sync_neg || t.v_sync_neg ||
            (t.refresh_hz!=50 && t.refresh_hz!=60) ||
            !((t.pixel_clock_khz==148500 && t.h_active==1920 && t.v_active==1080) ||
              (t.pixel_clock_khz==74250 && t.h_active==1280 && t.v_active==720)) ||
            h>3000 || v>1125 || h*v*t.refresh_hz!=t.pixel_clock_khz*1000u) return false;
        ShengDpTuParams params{};
        if (!sheng_dp_calc_tu(&t,rate,lanes,&params) || params.tu_size<32 || params.tu_size>64 ||
            !params.valid_upper || params.valid_upper>params.tu_size) return false;
        // VCO/2 is 810 MHz at RBR or 1350 MHz at HBR. Wide bus uses half the pixel clock for
        // PIXEL0 only. The MSA and link timings use the full pixel rate.
        const unsigned divisor=rate==270000 ? 200 : t.pixel_clock_khz==148500 ? 120 : 240;
        if (rate*5u*11u!=t.pixel_clock_khz/2*divisor) return false;
        m=11; n=(~(divisor-m))&0xffff; d=(~divisor)&0xffff;
        const unsigned scale=0x8000u/(divisor/2);
        mvid=5*m*scale;
        nvid=(divisor/2)*scale;
        ht=h;vt=v;
        hstart=t.h_blank-t.h_front_porch;vstart=t.v_blank-t.v_front_porch;
        sync=(unsigned(t.v_sync_width)<<16)|t.h_sync_width;
        active=(unsigned(t.v_active)<<16)|t.h_active;
        endX=ht-t.h_front_porch-1;
        startY=vstart*ht+hstart;
        endY=(vstart+t.v_active)*ht-t.h_front_porch-1;
        tu=params.tu_size-1;valid=params.valid_boundary;valid2=params.valid_boundary2;
        return uint64_t(mvid)*rate==uint64_t(nvid)*t.pixel_clock_khz;
    }
};
} // namespace chart

struct Video {
    enum Stage : unsigned { Off, Timing, Idle, Clock, Program, Play, Scan, Stopped };
    Stage stage=Off;
    unsigned frames=0, ready=0, flags=0, ticks=0;
    bool sent=false, idle=false, restored=false;
};
struct VideoBank {
    TxBank::Record fields[40]{};
};
// The board owns all plane buffers and clocks. This interface cannot
// accept a mode, pointer or physical address from the control plane.
struct Feed {
    void *context=nullptr;
    bool (*begin)(void *,const ShengDpTiming &)=nullptr;
    bool (*tick)(void *,unsigned)=nullptr;
    bool (*end)(void *)=nullptr;
    bool (*drain)(void *)=nullptr;
    bool valid() const {return context && begin && tick && end;}
};
// Poll the private IOMFB queue on the owning worker. Stop the stream as
// soon as either the display lease or the hardware frame counter stalls.
struct Stream {
    void *context=nullptr;
    bool (*open)(void *,const ShengDpTiming &)=nullptr;
    int (*next)(void *)=nullptr; // 0 failure, 1 continue, 2 orderly stop
    int (*event)(void *,unsigned &)=nullptr;
    bool (*validated)(void *,unsigned)=nullptr;
    Scratch *scratch=nullptr;
    nx_dock::Pulse *input=nullptr;
    bool valid() const {return context && open && next && event && validated && scratch;}
};
template<class Port>
class Pattern {
    Port &p;
    VideoBank &bank;
    Video &r;
    chart::Plan plan{};
    unsigned n=0,rootWrites=0;
    bool clockOn=false,started=false,command=false;
    Feed *input=nullptr;
    Stream *stream=nullptr;
    bool engaged=false;
    bool check(unsigned pa,unsigned field,unsigned expected) {return p.match(pa,field,expected);}
    bool local() {
        return p.mainlink && p.baseIdle() && p.routing() &&
            check(rbr::cb,rbr::branchMask,1) && check(rbr::intf,rbr::branchMask,1) &&
            check(rbr::gc+0x8054,rbr::branchMask,rbr::off) &&
            check(rbr::gc+0x8068,rbr::branchMask,rbr::off) &&
            check(rbr::root,3,0) && check(rbr::root+4,0x371f,0x101) && check(chart::lnk,3,1);
    }
    bool current() {return local() && p.attached();}
    bool set(unsigned pa,unsigned v) {
        unsigned prev=0;
        if (!chart::allowed(pa) || !current() || !p.get(pa,prev)) return false;
        if (v==prev) return true;
        if (n>=sizeof bank.fields/sizeof *bank.fields) return p.bad(pa,prev);
        bank.fields[n++]={pa,prev,v};
        return p.put(pa,v) && check(pa,UINT32_MAX,v);
    }
    bool unwind(unsigned limit) {
        while (n>limit) {
            const auto c=bank.fields[n-1];
            unsigned v=0;
            if (!local() || !p.get(c.pa,v)) return false;
            if (v!=c.old && (v!=c.last || !p.put(c.pa,c.old) || !check(c.pa,UINT32_MAX,c.old)))
                return p.bad(c.pa,v);
            --n;
        }
        return true;
    }
    bool until(unsigned pa,unsigned field,unsigned expected,bool release) {
        unsigned x=0;
        for (unsigned i=0;i<100;++i) {
            if (!local() || (!release && !p.bus.current()) || !p.get(pa,x)) return false;
            if ((x&field)==expected) return true;
            p.delayUs(20);
        }
        return p.bad(pa,x);
    }
    bool latch(bool release) {
        unsigned value=0;
        return local() && (release || p.bus.current()) &&
            check(chart::branch,rbr::branchMask,rbr::off) &&
            p.get(chart::pixel,value) && !(value&3) && p.put(chart::pixel,value|1u) &&
            until(chart::pixel,1,0,release);
    }
    bool enable() {
        using namespace chart;
        r.stage=Video::Idle;
        if (!current() || !check(pixel,3,0) || !check(pixel+4,0x371e,0) ||
            !check(branch,rbr::branchMask,rbr::off) || !check(irq2,UINT32_MAX,0) ||
            !check(lnk+4,UINT32_MAX,0) || !check(lnk+0x40,1,0) ||
            !check(p0,UINT32_MAX,0) || !check(p0+0x10,1,0) ||
            !check(p0+0x60,UINT32_MAX,0) || !check(p0+0x7c,UINT32_MAX,0)) return false;
        r.stage=Video::Clock;
        started=true;
        unsigned cfg=0;
        if (!p.get(pixel+4,cfg) || !set(pixel+8,plan.m) || !set(pixel+12,plan.n) ||
            !set(pixel+16,plan.d) || !set(pixel+4,(cfg&~0x371fu)|0x2201) || !latch(false)) return false;
        rootWrites=n;
        unsigned v=0;
        if (!current() || !p.get(branch,v) || (v&rbr::branchMask)!=rbr::off) return false;
        clockOn=true;
        if (!p.put(branch,v|1) || !until(branch,rbr::branchMask,1,false)) return false;
        p.pixelRun=true;
        return current();
    }
    bool configure() {
        using namespace chart;
        r.stage=Video::Program;
        unsigned intf=0,main=0;
        if (!current() || !check(p0,UINT32_MAX,0) || !check(p0+0x10,1,0) ||
            !check(p0+0x60,UINT32_MAX,0) || !check(p0+0x7c,UINT32_MAX,0) ||
            !p.get(p0+0x14,intf) || !p.get(lnk,main)) return false;
        if (!(set(lnk+0x10,plan.mvid) && set(lnk+0x18,plan.nvid) &&
            set(lnk+0x1c,(plan.vt<<16)|plan.ht) && set(lnk+0x20,(plan.vstart<<16)|plan.hstart) &&
            set(lnk+0x24,plan.sync) && set(lnk+0x28,plan.active) &&
            set(lnk+0x30,plan.valid) && set(lnk+0x4c,plan.tu) && set(lnk+0x34,plan.valid2) &&
            set(p0+0x14,intf|16))) return false;
        if (input) {
            // Real INTF0 pixels, no BIST and no second timing engine.
            unsigned v=0;
            return p.get(p0+0x10,v) && !(v&1) && set(p0+0x10,v|0x100) &&
                   set(p0+0x88,(main>>8)&1u) && check(p0,UINT32_MAX,0) &&
                   check(p0+0x60,UINT32_MAX,0);
        }
        return set(p0+0x18,(plan.ht<<16)|(plan.sync&65535)) &&
            set(p0+0x1c,plan.vt*plan.ht) && set(p0+0x20,0) && set(p0+0x24,(plan.sync>>16)*plan.ht) &&
            set(p0+0x28,0) && set(p0+0x2c,plan.startY) && set(p0+0x30,0) &&
            set(p0+0x34,plan.endY) && set(p0+0x38,0) && set(p0+0x3c,0) && set(p0+0x40,0) &&
            set(p0+0x44,0) && set(p0+0x48,0) && set(p0+0x4c,(plan.endX<<16)|plan.hstart) &&
            set(p0+0x50,0) && set(p0+0x58,0) && set(p0+0x60,0x100) && set(p0+0x64,5) &&
            set(p0,1) && set(p0+0x10,1);
    }
    bool collect(bool releasing) {
        using namespace chart;
        unsigned word=0;
        if (!local() || !p.get(irq2,word) || (word&~events)) return false;
        if (word && !p.put(irq2,word<<1)) return false;
        if (word&frame) ++r.frames;
        if (word&idle) {
            if (!releasing) return false;
            r.idle=true;
        }
        r.flags|=word;
        return true;
    }
    bool receiver(unsigned serial,bool attention=false) {
        if (!serial) return false;
        for (unsigned n=0;n<(attention?2u:1u);++n) {
            if (n) p.delayUs(200);
            Sink heartbeat{};
            if (!Transfer<Port>{p,heartbeat,*stream->scratch}.verifyVideo(p.r.before.count,p.r.sink.converter))
                return false;
        }
        return stream->validated(stream->context,serial);
    }
    bool desktop(const ShengDpTiming &t) {
        using namespace chart;
        unsigned serial=0;
        if (stream->event(stream->context,serial)!=1 || !receiver(serial) ||
            !stream->open(stream->context,t)) return false;
        unsigned previous=r.frames,held=0;
        for (unsigned cycle=1;;cycle=cycle==200?1:cycle+1) {
            p.delayUs(5000);
            if (!current() || !p.get(lnk+0x40,r.ready) || !(r.ready&1) || !collect(false)) return false;
            if (!(cycle%20)) {
                if (previous==r.frames) return false;
                previous=r.frames;
            }
            // A DP Attention is neither a low HPD nor evidence of a healthy
            // display. Freeze submissions until the GLINK owner has actually
            // acknowledged it. Then inspect DPCD under that exact serial.
            serial=0;
            const int service=stream->event(stream->context,serial);
            if (!serial || service<1 || service>3) return false;
            if (service==2) {
                if (++held>10) return false;
                continue;
            }
            if (held && service!=3) return false;
            held=0;
            if ((cycle==200 || service==3) && !receiver(serial,service==3)) return false;
            if (stream->input && stream->input->tick()<0) return false;
            const int rc=stream->next(stream->context);
            if (rc!=1) return rc==2;
        }
    }
    bool play(const ShengDpTiming &t) {
        using namespace chart;
        r.stage=Video::Play;
        if (!current() || !check(irq2,UINT32_MAX,0)) return false;
        if (input) {
            engaged=true;
            if (!input->begin(input->context,t) || !current() || !check(irq2,UINT32_MAX,0)) return false;
        }
        command=true;
        if (!p.put(lnk+4,0x80)) return false;
        for (unsigned i=0;i<100;++i) {
            if (!current() || !collect(false) || !p.get(lnk+0x40,r.ready)) return false;
            if ((r.flags&video) && (r.ready&1)) break;
            p.delayUs(500);
        }
        if (!(r.flags&video) || !(r.ready&1)) return false;
        r.stage=Video::Scan;
        // Fit in the same short port lease as the USB trial. Demand
        // fresh frame completions throughout, not just READY_FOR_VIDEO.
        unsigned last=0;
        for (unsigned i=1;i<=120;++i) {
            p.delayUs(10000);
            if (stream && stream->input && stream->input->tick()!=1) return false;
            if (!current() || !p.get(lnk+0x40,r.ready) || !(r.ready&1) || !collect(false)) return false;
            if (input && !input->tick(input->context,i)) return false;
            r.ticks=i;
            if (!(i%10)) {
                if (r.frames==last) return false;
                last=r.frames;
            }
        }
        r.sent=r.frames>=12;
        return r.sent && (!stream || desktop(t));
    }
    bool stopVideo() {
        using namespace chart;
        if (!started) return true;
        if (!local()) return false;
        if (command) {
            // Request idle with both link and PIXEL0 still running.
            // Check and acknowledge the local completion, even on HPD loss.
            unsigned word=0;
            if (!p.get(lnk+4,word) || (word && word!=0x80)) return false;
            if (word || r.flags) {
                if (!p.put(lnk+4,0x100)) return false;
                for (unsigned i=0;i<100;++i) {
                    if (!collect(true)) return false;
                    if (r.idle) break;
                    p.delayUs(200);
                }
                if (!r.idle) return false;
            }
            if (!p.put(lnk+4,0) || !check(lnk+4,UINT32_MAX,0)) return false;
        }
        return true;
    }
    bool stop() {
        using namespace chart;
        if (stream && stream->input) stream->input->closing=true;
        // Let the last flip cross an INTF0 vblank before SEND_IDLE. Once
        // the link is idle a pending CTL latch need not clear any more.
        const bool drained=!engaged || !input->drain || input->drain(input->context);
        const bool quiet=stopVideo();
        // Even after HPD loss stop the local fetch engine if we retain
        // ownership. Never turn off PIXEL0 beneath a running INTF0.
        if (engaged && !input->end(input->context)) return false;
        if (!quiet || !drained || !started) return quiet && drained;
        if (clockOn) {
            unsigned v=0;
            if (!p.get(branch,v)) return false;
            if ((v&rbr::branchMask)!=rbr::off) {
                if ((v&rbr::branchMask)!=1 || !unwind(rootWrites) ||
                    (command && (!collect(true) || !check(irq2,UINT32_MAX,0))) ||
                    !check(p0,UINT32_MAX,0) || !check(p0+0x10,1,0) || !check(p0+0x60,UINT32_MAX,0) ||
                    !p.put(branch,v&~1u) || !until(branch,rbr::branchMask,rbr::off,true)) return false;
            } else if (n!=rootWrites) return false;
            p.pixelRun=false;
        }
        return local() && check(pixel,3,0) && check(branch,rbr::branchMask,rbr::off) &&
               unwind(0) && latch(true) && check(pixel+4,0x371e,0);
    }
public:
    Pattern(Port &port,VideoBank &storage,Video &status):p(port),bank(storage),r(status) {}
    bool show(const ShengDpTiming &t,Feed *source=nullptr,Stream *live=nullptr) {
        if ((source && !source->valid()) || (live && (!source || !live->valid()))) return false;
        input=source;
        stream=live;
        r.stage=Video::Timing;
        const bool ok=plan.select(t,p.r.before.count,p.r.link.khz) && enable() && configure() && play(t);
        r.restored=stop();
        if (!r.restored) p.videoHeld=true;
        if (!ok || !r.restored || !r.idle || !current()) return false;
        r.stage=Video::Stopped;
        return true;
    }
};
} // namespace nx_dp_aux
