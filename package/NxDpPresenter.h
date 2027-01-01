// SPDX-License-Identifier: BSD-2-Clause-Patent
// DPU worker side of the NX729J external display. Swap retirement is
// tied to both the CTL shadow flush and a subsequent INTF0 frame.
#pragma once
#include "NxDpuScan.h"
namespace nx_desk {
enum Exit : unsigned { None, Stopped, Link, Client, Panel, Latch, Supply, Sink, Mapping };
template<class Bus>
class Presenter {
    Bus &b;
    nx_dpu::Plane<Bus> &plane;
    Portal &port;
    nx_dp_aux::Scratch &receiver;
    unsigned gen,lanes;
    Exit &reason;
    unsigned last=0,beat=0,ticket=0,when=0;
    uint64_t since=0,seen=0,frameAt=0,commit=0,check=0,now=0;
    bool failed(Exit e) {if (!reason) reason=e;return false;}
    bool validated(unsigned serial) {
        const auto t=b.nowMs();
        if (!t || (check && (t<check || t-check>=2200)) || !b.desktopCheck(serial))
            return failed(Sink);
        check=t;
        port.checked();
        return true;
    }
    bool open(const ShengDpTiming &t) {
        bool busy=false;
        since=seen=frameAt=now=b.nowMs();
        if (!check || now<check || now-check>=100 || b.desktopLease()!=1 ||
            !plane.observe(last,busy) || busy || !plane.qualified()) return failed(Panel);
        if (!port.publish(gen,lanes,t,receiver.snap,receiver.raw) || !b.desktopSignal()) return failed(Client);
        return true;
    }
    int next() {
        const auto value=b.desktopLease();
        if (value==2) {reason=Stopped;return 2;}
        if (value!=1) return failed(Supply);
        const auto t=b.nowMs();
        if (t<now || t-now>=100 || t<check || t-check>=2200) return failed(Link);
        now=t;
        if (!port.visible() || port.broken()) return failed(Client);
        const auto pulse=port.beats();
        if (beat!=pulse) {beat=pulse;seen=t;}
        if (t-seen>=(beat?750u:3000u)) return failed(Client);
        unsigned frame=0;
        bool pending=false;
        if (!plane.observe(frame,pending)) return failed(Panel);
        const unsigned elapsed=frame-last;
        if (elapsed>8 || t-frameAt>=120) return failed(Panel);
        if (ticket) {
            if (t-commit>=120) return failed(Latch);
            if (!pending && frame!=when) {
                if (!port.retire(ticket)) return failed(Latch);
                ticket=0;
            }
        } else if (pending) return failed(Latch);
        if (elapsed) {
            last=frame;
            frameAt=t;
            port.vblank(elapsed);
            if (!b.desktopSignal()) return failed(Client);
        }
        if (!ticket) {
            Frame f{};
            ticket=port.pull(f);
            if (ticket) {
                if (!plane.swap(f,when)) return failed(Mapping);
                commit=t;
            }
        }
        return 1;
    }
public:
    Presenter(Bus &io,nx_dpu::Plane<Bus> &p,Portal &out,nx_dp_aux::Scratch &s,
              unsigned generation,unsigned count,Exit &why):
        b(io),plane(p),port(out),receiver(s),gen(generation),lanes(count),reason(why) {}
    nx_dp_aux::Stream stream() {
        return {this,[](void *p,const ShengDpTiming &t){return static_cast<Presenter *>(p)->open(t);},
            [](void *p){return static_cast<Presenter *>(p)->next();},
            [](void *p,unsigned &serial){return static_cast<Presenter *>(p)->b.desktopEvent(serial);},
            [](void *p,unsigned serial){return static_cast<Presenter *>(p)->validated(serial);},&receiver};
    }
    // No unmap request until the board has stopped INTF0 and withdrawn
    // CTL_FETCH_PIPE_ACTIVE. A failed release permanently pins mappings.
    bool close(const nx_dpu::Report &r) {
        if (!reason) reason=Link;
        if (!port.visible()) return false;
        port.suspend();
        const bool safe=r.released && !r.active && !r.retained;
        port.finish(safe);
        return b.desktopSignal() && safe && reason==Stopped;
    }
};
} // namespace nx_desk
