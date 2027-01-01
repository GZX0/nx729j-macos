// SPDX-License-Identifier: BSD-2-Clause-Patent
// The IOKit half of the USB2 portal. Keep IOKit object identity out of
// the hardware worker. A detached device cannot acquire a reused slot,
// address or pipe. All methods run under the portal lock.
#pragma once
#include "NxNativePipe.h"
namespace nx_usb::xhci::native {
class Binding {
    struct DeviceLink {
        Route route{};
        void *device=nullptr;
        bool orphan=false;
    } bound[MaxSlots]{};
    struct PipeLink {
        void *pipe=nullptr;
        uint64_t cookie=0;
        unsigned ep=0;
    } pipes[Depth]{};
    uint64_t creating=0;
    void *provisional=nullptr;
    static bool pointsTo(const Route &r,unsigned raw,bool rootCall) {
        if (r.slot==1)
            return rootCall && (!raw || raw==1 || raw==Root || raw==(Root&0xffffff));
        if (rootCall) return false;
        // A compact xHC route or the exact IORegistry LocationID.
        // A bare local socket is ambiguous on a two-tier tree and
        // is never sufficient to bind a downstream device.
        const unsigned location=Root | ((r.port&15)<<16) | ((r.port>>4)<<12);
        return raw==r.port || raw==location || raw==(location&0xffffff);
    }
    bool hasParent(const Route &r) const {
        if (r.slot!=1 && !root()) return false;
        if (!r.parent) return true;
        if (r.slot && r.slot<=MaxSlots && bound[r.slot-1].orphan) return false;
        for (const auto &b:bound) if (b.device && r.below(b.route)) return true;
        return false;
    }
public:
    static constexpr unsigned Bus=0x06000000,Root=Bus|0x00100000;
    bool root() const { return bound[0].device!=nullptr; }
    uint64_t device(const void *d) const {
        if (d && d==provisional) return creating;
        if (d) for (const auto &b:bound) if (d==b.device) return b.route.cookie;
        return 0;
    }
    // The host family can construct the default pipe inside createDevice.
    // Only its calling thread may adopt the exact address reserved above.
    // No speculative port/speed match, no second object and no HID pipe.
    bool early(const Mailbox &m,void *d,unsigned addr,const uint8_t *descriptor) {
        if (!creating || !d || device(d) || provisional) return false;
        const auto *r=m.find(creating);
        unsigned ep=0;
        if (!r || !hasParent(*r) || addr!=r->address || !endpoint(*r,descriptor,ep) || ep) return false;
        provisional=d;
        return true;
    }
    void *earlyDevice() const {return provisional;}
    bool allowed(const void *d,const Request &req) const {
        if (!d || d!=provisional) return d!=nullptr;
        const auto &q=req.setup;
        return !req.ep && req.cookie==creating && q.type==0x80 && q.command==6 &&
            q.value==0x100 && !q.index && q.length && q.length<=64;
    }
    bool reserve(const Mailbox &m,unsigned speed,unsigned raw,bool rootCall,Route &out) {
        if (creating || speed>2 || rootCall==root()) return false;
        const Route *candidate=nullptr;
        for (unsigned j=0;j<MaxSlots;++j) {
            const auto *p=m.at(j);
            if (!p || p->appleSpeed()!=speed || !pointsTo(*p,raw,rootCall)) continue;
            if (candidate) return false;
            candidate=p;
        }
        if (!candidate || !candidate->valid() || !hasParent(*candidate)) return false;
        for (const auto &old:bound) if (old.device &&
            (old.route.slot==candidate->slot || old.route.address==candidate->address ||
             old.route.port==candidate->port)) return false;
        out=*candidate;
        creating=out.cookie;
        return true;
    }
    bool bind(const Mailbox &m,uint64_t cookie,void *d) {
        if (!cookie || creating!=cookie) return false;
        const auto *r=m.find(cookie);
        if (!d || !r || !hasParent(*r) || (provisional?d!=provisional:device(d)!=0) ||
            bound[r->slot-1].device || (r->slot!=1 && !root())) {
            if (provisional) disable(provisional);
            creating=0;
            return false;
        }
        provisional=nullptr;
        creating=0;
        bound[r->slot-1]={*r,d};
        return true;
    }
    bool disable(const void *d) {
        if (!d) return false;
        if (d==provisional) {
            for (auto &p:pipes) if (p.cookie==creating) p={};
            provisional=nullptr;
            creating=0;
            return true;
        }
        for (auto &b:bound) if (d==b.device) {
            if (b.route.hub) for (auto &child:bound) if (child.route.parent==b.route.cookie) {
                // The same hub may be re-created by the host stack while
                // a different workloop is still closing its old devices.
                child.orphan=true;
                for (auto &p:pipes) if (p.cookie==child.route.cookie) p={};
            }
            for (auto &p:pipes) if (p.cookie==b.route.cookie) p={};
            b={};
            return true;
        }
        return false;
    }
    static bool endpoint(const Route &r,const uint8_t *p,unsigned &ep) {
        ep=0;
        if (!p) return true; // default control pipe
        if (p[0]<7 || p[1]!=5) return false;
        if (!(p[2]&15)) return !p[2] && !p[3];
        const auto *in=r.pipe(p[2]);
        if (!in || p[0]!=7 || p[3]!=3 || (unsigned(p[4])|(unsigned(p[5])<<8))!=in->packet ||
            p[6]!=in->interval) return false;
        ep=p[2];
        return true;
    }
    bool open(const Mailbox &m,void *d,void *pipe,uint64_t cookie,unsigned ep) {
        if (!d || !pipe || device(d)!=cookie || (d==provisional && ep)) return false;
        const auto *r=m.find(cookie);
        if (!r || !hasParent(*r) || (ep && !r->pipe(ep))) return false;
        PipeLink *free=nullptr;
        for (auto &p:pipes) {
            if (pipe==p.pipe || ((ep || d==provisional) && p.cookie==cookie && p.ep==ep)) return false;
            if (!p.pipe && !free) free=&p;
        }
        if (!free) return false;
        *free={pipe,cookie,ep};
        return true;
    }
    bool close(const void *pipe) {
        if (pipe) for (auto &p:pipes) if (pipe==p.pipe) { p={};return true; }
        return false;
    }
    bool resolve(const Mailbox &m,const void *d,const void *pipe,Request &r) const {
        const auto cookie=device(d);
        const auto *route=m.find(cookie);
        if (!cookie || !route || !hasParent(*route)) return false;
        r={};r.cookie=cookie;
        if (!pipe) return true;
        for (const auto &p:pipes) if (pipe==p.pipe && cookie==p.cookie) {r.ep=p.ep;return true;}
        return false;
    }
};
} // namespace nx_usb::xhci::native
