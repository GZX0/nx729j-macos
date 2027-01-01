// SPDX-License-Identifier: BSD-2-Clause-Patent
// One or two powered high-speed hubs at alternate 0. The four slots
// below the root are shared by HID devices and at most one extra hub.
// The existing DWC3/xHCI owner remains the only writer of the DMA window.
// The operating system drives hub class requests and controls device
// selection. Only complete, revalidated standard descriptors cross over.
#pragma once
#include "NxNativePipe.h"
#include "NxNativeReport.h"

namespace nx_usb::xhci::native {
using hid::Failure;
using hid::Device;
using hid::High;
using hid::Low;
using hid::Full;
static_assert(MaxBytes==Device::maxBytes);
struct Counts {
    unsigned ports=0, address=0, isolates=0, selected=0;
    unsigned control=0, bitmap=0, blocked=0, stale=0;
    unsigned keys=0, mouse=0, online=0, lost=0;
};

// Event and completion queues are private to the portal. These data and
// callbacks never carry IOKit request, pipe, memory or workloop pointers.
struct Portal {
    void *opaque=nullptr;
    bool (*link)(void *,const Route &)=nullptr;
    bool (*unlink)(void *,uint64_t)=nullptr;
    bool (*active)(void *)=nullptr;
    bool (*next)(void *,uint64_t,Work &)=nullptr;
    bool (*submit)(void *,const Work &,Result,const uint8_t *,unsigned)=nullptr;
    void (*end)(void *)=nullptr;
    void (*status)(void *,const Counts &)=nullptr;
    bool available() const {
        return opaque && link && unlink && active && next && submit && end && status;
    }
    bool publish(const Route &r) {return link(opaque,r);}
    bool remove(uint64_t cookie) {return unlink(opaque,cookie);}
    bool online() const {return active(opaque);}
    bool take(uint64_t t,Work &w) {return next(opaque,t,w);}
    bool finish(const Work &w,Result r,const uint8_t *d,unsigned n) {return submit(opaque,w,r,d,n);}
    void report(const Counts &s) {status(opaque,s);}
    void stop() {end(opaque);}
};

struct Function {
    Route route{};
    Device dev{};
    hid::Endpoint indicator{};
    uint8_t identity[18]{}, config[MaxBytes]{}, report[2][MaxBytes]{};
    unsigned size=0;
    struct Interface {
        Framing framing{};
        uint64_t pending=0;
        unsigned protocol=1;
        unsigned hidOffset=0;
    } iface[2]{};
    bool selected=false;
};
struct State {
    enum Phase : uint8_t { Idle, Reset, Recover, Address };
    struct Port {
        uint64_t since=0;
        uint32_t raw=0;
        unsigned slot=0;
        bool seen=false,ignored=false;
    } ports[32]{}; // 1..15 on the dock, 17..31 on the secondary hub
    struct Branch {
        unsigned upstream=0, slot=0;
        uint64_t selectedAt=0;
        HubConfig cfg{};
        HubDetails hub{};
        uint8_t descriptor[HubDetails::maxBytes]{};
        bool enabled=false;
    } fork{};
    struct Outlets {
        uint64_t since=0, checked=0;
        uint32_t issued=0, raised=0, blocked=0;
        unsigned warming=0;
        bool allow=false, timing=false;
    } power{};
    Function nodes[MaxSlots-1]{};
    uint8_t identity[18]{}, config[HubConfig::maxBytes]{}, descriptor[HubDetails::maxBytes]{};
    uint8_t reply[MaxBytes]{};
    unsigned size=0, bytes=0;
    uint64_t serial=0,epoch=0,now=0,turn=0,check=0,lastPort=0,stage=0,resetAt=0;
    unsigned root=0,owner=0,walker=0,allocated=0;
    Phase phase=Idle;
    Counts totals{};
    HubConfig cfg{};
    HubDetails hub{};
    Failure error=Failure::None;
    bool active=false,closing=false;
    // Clear in place. In particular never put four descriptor buffers
    // on a kernel stack via an aggregate assignment.
    void clear() {
        auto *p=reinterpret_cast<volatile uint8_t *>(this);
        for (unsigned i=0;i<sizeof(*this);++i) p[i]=0;
    }
};
struct Service {
    Portal portal{};
    State state{};
};

template<class Transfer,class Bridge>
class Engine {
    Transfer &tx;
    Bridge &io;
    State &s;
    static bool equal(const uint8_t *a,const uint8_t *b,unsigned n) {
        for (unsigned i=0;i<n;++i) if (a[i]!=b[i]) return false;
        return true;
    }
    bool fail(Failure f) {if (s.error==Failure::None) s.error=f; return false;}
    bool live() {return (s.active && tx.live(s.epoch)) || fail(Failure::Lease);}
    static unsigned rate(unsigned bits) {return bits&0x200?Low:bits&0x400?High:Full;}
    static bool usable(uint32_t bits) {return (bits&0x117)==0x103;}
    static Input input(unsigned ep,unsigned interval,unsigned packet) {
        return {uint8_t(ep),uint8_t(interval),uint16_t(packet)};
    }
    bool ctl(unsigned slot,unsigned type,unsigned req,unsigned value,unsigned index,
             uint8_t *p=nullptr,unsigned n=0) {
        return (live() && tx.control(slot,type,req,value,index,p,n) && live()) || fail(Failure::Transfer);
    }
    static bool secondary(unsigned id) {return id>16;}
    static unsigned socket(unsigned id) {return id&15;}
    unsigned through(unsigned id) const {return secondary(id)?s.fork.slot:1u;}
    unsigned local(const Route &route) const {
        return route.parent?16+route.socket():route.port;
    }
    HubDetails &details(unsigned id) {return secondary(id)?s.fork.hub:s.hub;}
    bool hubHealth(unsigned slot=1) {
        if (slot!=1 && (!slot || slot!=s.fork.slot)) return fail(Failure::Hub);
        const auto number=slot==1?s.cfg.number:s.fork.cfg.number;
        uint8_t b[4]{};
        if (!ctl(slot,0x80,0,0,0,b,2) || (b[0]&0xfd)!=1 || b[1] ||
            !ctl(slot,0x80,8,0,0,b,1) || b[0]!=number ||
            !ctl(slot,0xa0,0,0,0,b,4) || b[0] || b[1] || b[2] || b[3])
            return fail(Failure::Power);
        return true;
    }
#include "NxNativeOutlets.inc"
    bool identity(uint32_t id) {
        uint8_t h[9]{};
        const auto &c=s.cfg;
        const auto &d=s.hub;
        const unsigned len=7+2*((d.ports+8)/8);
        if (len>sizeof s.descriptor || !tx.hubDescriptor(0x100,s.identity,18)) return false;
        const auto *p=s.identity;
        const unsigned bcd=HubConfig::le16(p+2);
        if (p[0]!=18 || p[1]!=1 || (bcd!=0x200 && bcd!=0x201 && bcd!=0x210) ||
            p[4]!=9 || p[5] || p[6]!=c.protocol || p[7]!=64 || p[17]!=1 ||
            !(id&65535) || (id&65535)==65535 ||
            HubConfig::le16(p+8)!=(id&65535) || HubConfig::le16(p+10)!=(id>>16) ||
            !tx.hubDescriptor(0x200,h,9)) return false;
        s.size=HubConfig::size(h,High,c.protocol);
        HubConfig a{};
        HubDetails b{};
        return s.size && s.size<=sizeof s.config && tx.hubDescriptor(0x200,s.config,s.size) &&
            HubConfig::parse(h,s.config,s.size,High,c.protocol,a) && a.number==c.number &&
            a.selfPowered && a.multiTt==c.multiTt && a.remoteWake==c.remoteWake &&
            a.maxMa==c.maxMa && a.endpoint==c.endpoint && a.interval==c.interval &&
            a.packet==c.packet && a.payload==c.payload &&
            tx.hubDescriptor(0x2900,s.descriptor,len) &&
            HubDetails::parse(s.descriptor,len,High,c,b) && b.ttBits==d.ttBits &&
            b.ports==d.ports && b.powerGoodMs==d.powerGoodMs && b.controllerMa==d.controllerMa &&
            b.compound==d.compound && b.indicators==d.indicators && b.power==d.power &&
            b.protection==d.protection && b.fixed==d.fixed && hubHealth();
    }
    void idle(unsigned port) {
        if (s.owner==port) {s.owner=0; s.phase=State::Idle;}
    }
    bool dropOne(unsigned port,bool removed) {
        auto &p=s.ports[port];
        idle(port);
        if (!p.slot) return true;
        auto &d=s.nodes[p.slot-2];
        if (d.route.cookie && !s.closing && !io.remove(d.route.cookie)) return fail(Failure::Lease);
        if (d.selected) s.totals.online-=d.dev.count;
        if (removed) ++s.totals.lost;
        tx.close(p.slot,removed);
        auto *bytes=reinterpret_cast<volatile uint8_t *>(&d);
        for (unsigned j=0;j<sizeof d;++j) bytes[j]=0;
        p.slot=0;
        --s.allocated;
        return live();
    }
    bool drop(unsigned port,bool removed) {
        // Revoke descendants and their pending replies before the TT.
        // Never send a status query to a vanished downstream socket.
        if (s.fork.slot && port==s.fork.upstream) {
            for (unsigned j=17;j<32;++j) {
                if (!dropOne(j,removed)) return false;
                s.ports[j]={};
            }
            if (s.power.raised&0xfffe0000u) {
                if (removed || !s.closing || !restorePower(16)) return fail(Failure::Power);
            }
            if (!dropOne(port,removed)) return false;
            s.fork={};
            s.totals.ports=s.hub.ports;
            return true;
        }
        return dropOne(port,removed);
    }
    bool readPort(unsigned id) {
        uint8_t b[4]{};
        if (id>=32 || !socket(id) || socket(id)>details(id).ports ||
            !ctl(through(id),0xa3,0,0,socket(id),b,4)) return false;
        const uint32_t bits=HubConfig::le16(b),change=HubConfig::le16(b+2);
        const auto raw=bits|(change<<16);
        const auto result=details(id).port(socket(id),High,raw);
        if (result==HubDetails::State::Fault || ((bits&1) && !(bits&0x100))) return fail(Failure::Power);
        if (result!=HubDetails::State::Ok || (bits&0x1804) || (change&0x24))
            return fail(Failure::Hub);
        const auto bit=1u<<id;
        if (raw) s.power.blocked|=bit;
        if (!s.closing && (s.power.raised&bit) && s.power.warming!=id && !(bits&0x100))
            return fail(Failure::Power);
        auto &p=s.ports[id];
        if (!p.seen || ((bits^p.raw)&1) || ((change&1) && !(p.raw&(1u<<16)))) p.since=s.now;
        p.seen=true;
        p.raw=raw;
        if (!(bits&1) || (change&1)) {
            if (p.slot && (bits&2)) return fail(Failure::Hub);
            p.ignored=false;
            if (!drop(id,true)) return false;
        } else if (p.slot && (!usable(bits) || (change&2) ||
                   rate(bits)!=s.nodes[p.slot-2].route.speed || tx.quarantined(p.slot))) {
            return fail(Failure::Hub);
        }
        return true;
    }
    bool branchPresent() {
        if (!s.fork.slot || !readPort(s.fork.upstream)) return false;
        if (!s.fork.slot) return true; // readPort retired the entire subtree
        const auto &up=s.ports[s.fork.upstream];
        return (up.slot==s.fork.slot && usable(up.raw) && rate(up.raw)==High &&
                !(up.raw&(3u<<16))) || fail(Failure::Hub);
    }
    bool status(unsigned id) {
        if (secondary(id)) {
            if (!branchPresent()) return false;
            if (!s.fork.slot) return true; // already retired
            if (!s.fork.enabled) return fail(Failure::Hub);
        }
        return readPort(id);
    }
    bool isolate(unsigned id) {
        // Do not release an address that could still answer traffic.
        if (!status(id)) return false;
        auto &p=s.ports[id];
        if (!p.slot) return true;
        if (!usable(p.raw) || !ctl(through(id),0x23,1,1,socket(id)) || !drop(id,false) ||
            !status(id) || (p.raw&2)) return fail(Failure::Hub);
        p.ignored=true;
        ++s.totals.isolates;
        return true;
    }
    bool announce(unsigned id) {
        if (!status(id)) return false;
        const auto &p=s.ports[id];
        if (!p.slot) return true;
        auto &r=s.nodes[p.slot-2].route;
        if (tx.assigned(p.slot)!=r.address || !hubHealth() || !live() || s.serial==UINT64_MAX)
            return fail(Failure::Slot);
        if (secondary(id) && !hubHealth(s.fork.slot)) return false;
        r.cookie=++s.serial;
        if (!r.valid() || !io.publish(r)) {r.cookie=0;return fail(Failure::Slot);}
        ++s.totals.address;
        idle(id);
        return true;
    }
    bool describeBranch(unsigned id,Function &d,const uint8_t (&cfg)[9]) {
        auto &r=d.route;
        const auto *dev=d.identity;
        const auto bcd=HubConfig::le16(dev+2);
        const unsigned protocol=dev[6];
        if (s.fork.slot || secondary(id) || r.speed!=High || dev[4]!=9 || dev[5] ||
            (protocol!=1 && protocol!=2) || (bcd!=0x200 && bcd!=0x201 && bcd!=0x210))
            return isolate(id);
        d.size=HubConfig::size(cfg,High,protocol);
        if (!d.size || d.size>sizeof d.config) return isolate(id);
        if (!ctl(r.slot,0x80,6,0x200,0,d.config,d.size)) return false;
        HubConfig c{};
        if (!HubConfig::parse(cfg,d.config,d.size,High,protocol,c) || !c.selfPowered ||
            c.maxMa>100 || c.payload!=c.packet) return isolate(id);
        uint8_t power[2]{},current=255;
        if (!ctl(r.slot,0x80,8,0,0,&current,1) || current ||
            !ctl(r.slot,0x80,0,0,0,power,2)) return fail(Failure::Transfer);
        if (power[0]!=1 || power[1]) return isolate(id);
        // The OS must choose the physical configuration before we
        // configure the endpoints or activate a translator.
        r.hub=true;r.in[0]=input(c.endpoint,c.interval,c.packet);
        s.fork.upstream=id;s.fork.slot=r.slot;s.fork.cfg=c;
        return announce(id);
    }
    bool mapHid(Function &d,bool composite) {
        // Device::parse has verified every descriptor boundary, endpoint
        // address, association range and power request. Walk the actual
        // offsets instead of assuming a packed, fixed-size interface.
        const auto *body=d.config;
        unsigned pos=9,k=0,groups=0;
        for (unsigned j=0;j<body[4];++j) {
            if (pos+2<=d.size && body[pos+1]==0x0b) {pos+=8;++groups;}
            if (pos+9>d.size) return false;
            const auto *iface=body+pos;
            pos+=9;
            if (iface[5]!=0xff) {
                if (pos+9>d.size || body[pos]!=9 || body[pos+1]!=0x21 || body[pos+5]!=1 ||
                    HubConfig::le16(body+pos+7)>MaxBytes) return false;
                if (iface[6]==1) {
                    if (k>=d.dev.count) return false;
                    const auto &e=d.dev.endpoints[k];
                    if (iface[2]!=e.interface || iface[7]!=e.protocol ||
                        !e.reportBytes || e.reportBytes>MaxBytes) return false;
                    d.iface[k].hidOffset=pos;
                    d.route.in[k]=input(e.address,e.interval,e.packet);
                    if (e.protocol==hid::Keyboard) {
                        d.route.keyboard=e.interface;
                        for (unsigned index=0;index<iface[4];++index) {
                            const auto off=pos+9+7*index;
                            if (off+7>d.size) return false;
                            const auto *p=body+off;
                            if (p[2]&128) continue;
                            if (d.indicator.address) return false;
                            const auto packet=HubConfig::le16(p+4);
                            d.indicator={e.interface,hid::Keyboard,p[2],packet,p[6],e.reportBytes};
                            d.route.indicator=input(p[2],p[6],packet);
                        }
                    }
                    ++k;
                }
                pos+=9;
            }
            // The OS gets the original configuration. Siblings do not
            // acquire a control grammar, transfer ring or class reports.
            pos+=7u*iface[4];
            if (pos>d.size) return false;
        }
        return k && k==d.dev.count && pos==d.size && (!composite || groups);
    }
    bool describe(unsigned id) {
        auto &p=s.ports[id];
        auto &d=s.nodes[p.slot-2];
        auto &r=d.route;
        uint8_t head[8]{},cfg[9]{};
        if (!ctl(p.slot,0x80,6,0x100,0,head,8)) return false;
        const bool more=!secondary(id) && !s.fork.slot && r.speed==High &&
            head[4]==9 && !head[5] && (head[6]==1 || head[6]==2);
        const bool composite=r.speed!=Low && head[4]==0xef && head[5]==2 && head[6]==1;
        if (head[0]!=18 || head[1]!=1 || (!more && !composite && (head[4] || head[5] || head[6])) ||
            !Device::packet(r.speed,head[7])) return isolate(id);
        if (r.speed==Full && head[7]!=8 && !tx.packet(p.slot,head[7])) return fail(Failure::Slot);
        if (!ctl(p.slot,0x80,6,0x100,0,d.identity,18) || !equal(head,d.identity,8))
            return fail(Failure::Transfer);
        const auto vid=HubConfig::le16(d.identity+8);
        if (d.identity[17]!=1 || !vid || vid==65535) return isolate(id);
        if (!ctl(p.slot,0x80,6,0x200,0,cfg,9)) return false;
        if (more) return describeBranch(id,d,cfg);
        d.size=Device::bytes(cfg);
        if (!d.size) return isolate(id);
        if (!ctl(p.slot,0x80,6,0x200,0,d.config,d.size)) return false;
        if (!Device::parse(cfg,d.config,d.size,r.speed,d.dev) ||
            (secondary(id) && d.dev.maxMa>100) || !mapHid(d,composite)) return isolate(id);
        return announce(id);
    }
    bool advance() {
        if (!s.owner) return true;
        const auto id=s.owner;
        auto &p=s.ports[id];
        if (!status(id)) return false;
        if (!s.owner) return true;
        if (s.now-s.resetAt>500) return fail(Failure::Reset);
        if (s.phase==State::Reset) {
            if ((p.raw&16) || !(p.raw&(16u<<16))) return true;
            if (!usable(p.raw)) return fail(Failure::Reset);
            s.phase=State::Recover; s.stage=s.now;
            return true;
        }
        if (!usable(p.raw) || (p.raw&(2u<<16))) return fail(Failure::Reset);
        if (s.phase==State::Recover) {
            if (s.now-s.stage<10) return true;
            const unsigned speed=rate(p.raw);
            const unsigned slot=tx.address(through(id),s.root,socket(id),speed,details(id).ttBits);
            if (slot<2 || slot>MaxSlots || s.nodes[slot-2].route.slot) return fail(Failure::Slot);
            p.slot=slot;
            ++s.allocated;
            auto &r=s.nodes[slot-2].route;
            // Slots are wiped bytewise on unplug. Restore all sentinels,
            // including the absence of a keyboard on a re-used hub slot.
            r={};
            r.slot=slot; r.speed=speed; r.port=id; r.address=tx.assigned(slot);
            if (secondary(id)) {
                r.parent=s.nodes[s.fork.slot-2].route.cookie;
                r.port=s.fork.upstream|(socket(id)<<4);
            }
            if (!r.address) return fail(Failure::Slot);
            s.phase=State::Address; s.stage=s.now;
            return true;
        }
        return s.phase==State::Address && (s.now-s.stage<2 || describe(id));
    }
    Result copy(const Request &r,const uint8_t *src,unsigned n) {
        if (!src || n>MaxBytes) return Result::Fault;
        if (!r.ep && n>r.setup.length) n=r.setup.length;
        if (r.capacity<n) return Result::Limit;
        s.bytes=n;
        if (src!=s.reply) for (unsigned i=0;i<n;++i) s.reply[i]=src[i];
        return Result::Done;
    }
    Result portControl(const Request &r,unsigned slot) {
        const auto &q=r.setup;
        if (!q.index || q.index>(slot==1?s.hub:s.fork.hub).ports) return Result::Unsupported;
        if (slot!=1 && s.now-s.fork.selectedAt<s.fork.hub.powerGoodMs) return Result::Pending;
        const unsigned id=(slot==1?0u:16u)+q.index;
        const bool get=q.type==0xa3 && !q.command && !q.value && q.length==4;
        const bool set=q.type==0x23 && q.command==3 && !q.length && (q.value==4 || q.value==8);
        const bool clear=q.type==0x23 && q.command==1 && !q.length &&
            (q.value==1 || q.value==16 || q.value==17 || q.value==20);
        if (!(get || set || clear)) return Result::Unsupported;
        if (s.power.warming) return Result::Pending;
        if (!status(id)) return Result::Fault;
        if (slot!=1 && slot!=s.fork.slot) return Result::Gone;
        auto &p=s.ports[id];
        const auto raw=p.raw;
        if (get) {
            // Keep the actual status request pending through address
            // settlement. No fabricated reset or connection indication.
            if (s.owner==id && !(raw&16)) return Result::Pending;
            for (unsigned j=0;j<4;++j) s.reply[j]=uint8_t(raw>>(8*j));
            return copy(r,s.reply,4);
        }
        // The ordinary path still refuses all new power requests.
        if (set && q.value==8) return raw&0x100?Result::Done:requestPower(id);
        if (clear && q.value==1 && id==s.fork.upstream && (s.power.raised&0xfffe0000u))
            return Result::Unsupported;
        if (s.owner==id) return Result::Pending;
        if (clear) {
            if (q.value!=1 && !(raw&(1u<<q.value))) return Result::Done;
            if (q.value==1 && !(raw&2)) return Result::Done;
            if (!ctl(slot,0x23,1,q.value,q.index)) return Result::Fault;
            if (q.value==1 && !drop(id,false)) return Result::Fault;
            if (!status(id)) return Result::Fault;
            if (q.value==1 && (p.raw&2)) return Result::Fault;
            return Result::Done;
        }
        if (p.ignored || (raw&0x111)!=0x101 || (raw>>16) || p.slot) return Result::Unsupported;
        if (s.allocated>=MaxSlots-1) return Result::Limit;
        if (s.owner || s.now-p.since<100) return Result::Pending;
        if (!hubHealth() || (slot!=1 && !hubHealth(slot)) ||
            !ctl(slot,0x23,3,4,q.index)) return Result::Fault;
        s.resetAt=s.stage=s.now;
        s.owner=id;
        s.phase=State::Reset;
        return Result::Done;
    }
    Result selectBranch(Function &d) {
        auto &b=s.fork;
        const unsigned slot=d.route.slot;
        if (slot!=b.slot || slot<2 || !d.route.hub) return Result::Fault;
        if (b.enabled) return hubHealth(slot)?Result::Done:Result::Fault;
        if (!hubHealth() || !tx.branch(slot,b.cfg) || !ctl(slot,0,9,b.cfg.number,0) ||
            !hubHealth(slot) || tx.assigned(slot)!=d.route.address) return Result::Fault;
        uint8_t h[9]{};
        if (!ctl(slot,0xa0,6,0x2900,0,h,9)) return Result::Fault;
        const auto n=HubDetails::size(h,sizeof h,High);
        if (n<9 || n>sizeof b.descriptor || h[2]>15) return Result::Fault;
        if (n==9) {
            for (unsigned i=0;i<9;++i) b.descriptor[i]=h[i];
        } else if (!ctl(slot,0xa0,6,0x2900,0,b.descriptor,n) ||
                   !equal(h,b.descriptor,9)) return Result::Fault;
        if (!HubDetails::parse(b.descriptor,n,High,b.cfg,b.hub) || !b.hub.ttBits ||
            b.hub.controllerMa>100 || !hubHealth(slot) || !branchPresent()) return Result::Fault;
        if (!b.slot) return Result::Gone;
        if (!live() || !tx.translator(slot,b.hub) || !live()) return Result::Fault;
        b.enabled=true; b.selectedAt=s.now;
        s.totals.ports=s.hub.ports+b.hub.ports;
        return Result::Done;
    }
    Result hubRequest(const Request &r,Function *extra=nullptr) {
        const unsigned slot=extra?extra->route.slot:1;
        if (extra) {
            if (slot!=s.fork.slot || !branchPresent()) return Result::Fault;
            if (!s.fork.slot) return Result::Gone;
        }
        const auto &q=r.setup;
        const auto &cfg=extra?s.fork.cfg:s.cfg;
        const auto *des=extra?s.fork.descriptor:s.descriptor;
        if (!r.ep && !q.index) {
            if (q.type==0x80 && q.command==6 && q.value==0x100)
                return copy(r,extra?extra->identity:s.identity,18);
            if (q.type==0x80 && q.command==6 && q.value==0x200)
                return copy(r,extra?extra->config:s.config,extra?extra->size:s.size);
            if (!q.type && q.command==9 && q.value==cfg.number && !q.length) {
                if (extra) return selectBranch(*extra);
                return hubHealth()?Result::Done:Result::Fault;
            }
            if (q.type==0x80 && q.command==8 && !q.value && q.length==1) {
                const unsigned expect=extra && !s.fork.enabled?0:cfg.number;
                if (!ctl(slot,0x80,8,0,0,s.reply,1) || s.reply[0]!=expect) return Result::Fault;
                return copy(r,s.reply,1);
            }
            if (q.type==0x80 && !q.command && !q.value && q.length==2) {
                if (!ctl(slot,0x80,0,0,0,s.reply,2) || (s.reply[0]&0xfd)!=1 || s.reply[1])
                    return Result::Fault;
                return copy(r,s.reply,2);
            }
        }
        if (extra && !s.fork.enabled) return Result::Unsupported;
        if (r.ep) {
            if (r.ep!=cfg.endpoint) return Result::Unsupported;
            const int n=tx.bitmap(s.reply,sizeof s.reply,slot);
            if (extra && n==hid::lostTransfer) return branchPresent() && !s.fork.slot?
                Result::Gone:Result::Fault;
            if (n<0) return Result::Fault;
            if (!n) return Result::Pending;
            if (extra) {
                if (!branchPresent()) return Result::Fault;
                if (!s.fork.slot) return Result::Gone;
            }
            ++s.totals.bitmap;
            return copy(r,s.reply,unsigned(n));
        }
        if (q.type==0x23 || q.type==0xa3) return portControl(r,slot);
        if (q.index) return Result::Unsupported;
        if (q.type==0xa0 && q.command==6 && q.value==0x2900)
            return copy(r,des,des[0]);
        if (q.type==1 && q.command==11 && !q.value && !q.length)
            return hubHealth(slot)?Result::Done:Result::Fault;
        if (q.type==0xa0 && !q.command && !q.value && q.length==4) {
            if (!ctl(slot,0xa0,0,0,0,s.reply,4) || s.reply[0] || s.reply[1] || s.reply[2] || s.reply[3])
                return Result::Fault;
            return copy(r,s.reply,4);
        }
        return Result::Unsupported;
    }
    Result select(Function &d) {
        auto &r=d.route;
        auto &dev=d.dev;
        if (d.selected) return Result::Done;
        if (!hubHealth() || (r.parent && !hubHealth(s.fork.slot)) ||
            !tx.configure(r.slot,dev.endpoints,dev.count,dev.maxMa,
                          d.indicator.address?&d.indicator:nullptr) ||
            !ctl(r.slot,0,9,dev.number,0)) return Result::Fault;
        uint8_t number=0;
        if (!ctl(r.slot,0x80,8,0,0,&number,1) || number!=dev.number ||
            tx.assigned(r.slot)!=r.address) return Result::Fault;
        for (unsigned i=0;i<dev.count;++i) {
            auto &ep=dev.endpoints[i];
            if (!tx.reportDescriptor(r.slot,ep,d.report[i],ep.reportBytes)) return Result::Fault;
            if (!d.iface[i].framing.parse(d.report[i],ep.reportBytes,ep)) {
                // A malformed descriptor must not reach the host parser.
                return isolate(local(r))?Result::Gone:Result::Fault;
            }
            d.iface[i].protocol=1;
        }
        const auto port=local(r);
        if (!status(port)) return Result::Fault;
        if (!s.ports[port].slot) return Result::Gone;
        d.selected=true;
        s.totals.online+=d.dev.count;
        ++s.totals.selected;
        return Result::Done;
    }
    Result receive(const Work &w,Function &d,unsigned i) {
        auto &p=d.iface[i];
        auto &ep=d.dev.endpoints[i];
        const auto port=local(d.route);
        const auto n=tx.interrupt(d.route.slot,ep,s.reply,sizeof s.reply,true);
        if (n==hid::lostTransfer)
            return status(port) && !s.ports[port].slot ? Result::Gone:Result::Fault;
        if (n<0) return Result::Fault;
        if (!n) {
            if (!p.pending) p.pending=w.ticket;
            return Result::Pending;
        }
        if (!p.pending) return Result::Fault;
        const bool same=p.pending==w.ticket;
        p.pending=0;
        // An aborted interrupt may complete after its IOKit request
        // has been freed. Discard its bytes, including on ticket reuse.
        if (!same) {++s.totals.stale; return Result::Pending;}
        if (!status(port)) return Result::Fault;
        if (!s.ports[port].slot) return Result::Gone;
        if (p.protocol?!p.framing.matches(s.reply,unsigned(n)):
            n!=(ep.protocol==hid::Keyboard?8:3)) return Result::Fault;
        const auto rc=copy(w.request,s.reply,unsigned(n));
        if (rc==Result::Done) {
            if (ep.protocol==hid::Keyboard) ++s.totals.keys;
            else ++s.totals.mouse;
        }
        return rc;
    }
    Result childRequest(const Work &w,Function &d) {
        const auto &r=w.request;
        const auto &q=r.setup;
        const auto port=local(d.route);
        if ((!r.ep || r.output()) && !status(port)) return Result::Fault;
        if (!s.ports[port].slot) return Result::Gone;
        if (!r.ep && !q.index) {
            if (q.type==0x80 && q.command==6 && q.value==0x100)
                return copy(r,d.identity,18);
            if (q.type==0x80 && q.command==6 && q.value==0x200)
                return copy(r,d.config,d.size);
            if (!q.type && q.command==9 && q.value==d.dev.number && !q.length) return select(d);
            if (q.type==0x80 && q.command==8 && !q.value && q.length==1 && d.selected) {
                if (!ctl(d.route.slot,0x80,8,0,0,s.reply,1) || s.reply[0]!=d.dev.number)
                    return Result::Fault;
                return copy(r,s.reply,1);
            }
        }
        if (!d.selected) return Result::Unsupported;
        for (unsigned i=0;i<d.dev.count;++i) {
            const auto &ep=d.dev.endpoints[i];
            auto &f=d.iface[i];
            if (r.output()) {
                if (ep.protocol!=hid::Keyboard || ep.interface!=d.route.keyboard) continue;
                if (!r.indicator(d.route) || (f.protocol && !f.framing.indicators()))
                    return Result::Unsupported;
                if (!tx.nativeIndicators(d.route.slot,ep,r.ep,r.lights)) return Result::Fault;
                if (!status(port)) return Result::Fault;
                if (!s.ports[port].slot) return Result::Gone;
                s.reply[0]=0;s.bytes=1; // transfer count only
                return Result::Done;
            }
            if (r.ep) {
                if (r.ep==ep.address) return receive(w,d,i);
                continue;
            }
            if (q.index!=ep.interface) continue;
            if (q.type==0x81 && q.command==6 && q.value==0x2100)
                return copy(r,d.config+f.hidOffset,9);
            if (q.type==0x81 && q.command==6 && q.value==0x2200)
                return copy(r,d.report[i],ep.reportBytes);
            if (q.type==0x21 && q.command==11 && q.value<=1 && !q.length) {
                if (f.protocol==q.value) return Result::Done;
                if (f.pending) return Result::Unsupported;
                if (!tx.nativeProtocol(d.route.slot,ep,q.value)) return Result::Fault;
                f.protocol=q.value;
                return Result::Done;
            }
            // HID 1.11 7.2.4/7.2.5. Only the keyboard's required
            // idle-rate requests for all reports. No vendor command.
            if (ep.protocol==hid::Keyboard &&
                ((q.type==0x21 && q.command==10 && !(q.value&255) && !q.length) ||
                 (q.type==0xa1 && q.command==2 && !q.value && q.length==1 && !f.framing.hasIds()))) {
                const bool set=q.command==10;
                if (!tx.nativeIdle(d.route.slot,ep,set,q.value>>8,s.reply)) return Result::Fault;
                return set?Result::Done:copy(r,s.reply,1);
            }
            if (q.type==0x81 && q.command==10 && !q.value && q.length==1) {
                s.reply[0]=0; // Only alternate 0 can have been selected.
                return copy(r,s.reply,1);
            }
            if (q.type==0xa1 && q.command==3 && !q.value && q.length==1) {
                // The default follows HID 1.11 7.2.6. A change requires
                // a completed physical SET_PROTOCOL on this interface.
                s.reply[0]=uint8_t(f.protocol);
                return copy(r,s.reply,1);
            }
            if (q.type==1 && q.command==11 && !q.value && !q.length)
                return Result::Done; // this configuration has no alternate
        }
        return Result::Unsupported;
    }
    Result handle(const Work &w) {
        const auto &r=w.request;
        if (!w.ticket || !r.cookie || r.capacity>65535) return Result::Fault;
        if (r.cookie==1) {
            if (r.output() || r.lights || (r.ep?(!r.setup.empty() || !r.capacity):
                r.setup.length>r.capacity)) return Result::Unsupported;
            return hubRequest(r);
        }
        for (auto &d:s.nodes) if (d.route.cookie==r.cookie) {
            if (!r.valid(d.route)) return Result::Unsupported;
            return d.route.hub?hubRequest(r,&d):childRequest(w,d);
        }
        return Result::Gone;
    }
    void erase() {
        auto *p=static_cast<volatile uint8_t *>(s.reply);
        for (unsigned i=0;i<sizeof s.reply;++i) p[i]=0;
        s.bytes=0;
    }
public:
    Engine(Transfer &t,Bridge &p,State &storage): tx(t),io(p),s(storage) {}
    bool begin(uint64_t generation,unsigned root,uint32_t id,const HubConfig &cfg,const HubDetails &hub,
               bool allowOutlets=false) {
        if (s.active || s.closing || !generation || !root || !hub.ports || hub.ports>15 ||
            !hub.ttBits || !cfg.selfPowered || !tx.live(generation) || !tx.handoff(cfg,allowOutlets))
            return fail(Failure::Lease);
        s.power.allow=allowOutlets;
        s.active=true; s.epoch=generation; s.root=root; s.cfg=cfg; s.hub=hub;
        if (!identity(id)) return fail(Failure::Hub);
        Route r{};
        r.cookie=++s.serial;
        r.address=tx.assigned(1);r.speed=High;r.slot=1;
        r.in[0]=input(cfg.endpoint,cfg.interval,cfg.packet);
        if (!r.valid() || !live() || !io.publish(r)) return fail(Failure::Slot);
        s.totals.ports=hub.ports;
        io.report(s.totals);
        return true;
    }
    // A shared display may start before the OS finishes enumerating a
    // keyboard. Require a healthy powered downstream socket first. This
    // scan only reads the ports. Leave every change bit for the OS.
    bool displayReady(uint64_t now) {
        if (s.power.allow || !s.active || s.closing || s.error!=Failure::None || s.turn || s.now ||
            !now || !io.online() || !live() || !s.cfg.selfPowered || !hubHealth()) return false;
        s.now=now;
        for (unsigned port=1;port<=s.hub.ports;++port)
            if (!readPort(port)) return false;
        const auto &h=s.hub;
        const auto empty=h.powered & ~(h.connected|h.enabled|h.changed|h.fixed);
        return ((h.connected & h.powered) || empty) && hubHealth() && live() && io.online();
    }
    bool poll(uint64_t now) {
        if (s.closing || s.error!=Failure::None || !live() || !io.online()) return fail(Failure::Lease);
        if (now<s.now || (s.turn && now-s.now>=500) || s.turn==UINT64_MAX) return fail(Failure::Clock);
        s.now=now;
        ++s.turn;
        if (!advancePower()) return false;
        if (!advance()) return fail(Failure::Reset);
        if (s.turn==1 || now-s.check>=200) {
            if (!hubHealth()) return false;
            if (s.fork.enabled && (!branchPresent() || (s.fork.enabled && !hubHealth(s.fork.slot))))
                return false;
            s.check=now;
        }
        // Even with no queued interrupt, detect a removal on a quiet
        // pipe. Never clear change bits without the OS's request.
        if (s.turn==1 || now-s.lastPort>=16) {
            const bool walkBelow=s.fork.enabled && now-s.fork.selectedAt>=s.fork.hub.powerGoodMs;
            const auto count=s.hub.ports+(walkBelow?s.fork.hub.ports:0u);
            s.walker=s.walker%count+1;
            s.lastPort=now;
            if (!status(s.walker>s.hub.ports?16+s.walker-s.hub.ports:s.walker)) return false;
        }
        for (unsigned i=0;i<12;++i) {
            Work w{};
            if (!io.take(s.turn,w)) break;
            Result code=handle(w);
            if (!live() || !io.online()) code=Result::Fault;
            if (code==Result::Unsupported || code==Result::Limit) ++s.totals.blocked;
            if (code!=Result::Pending && !w.request.ep) ++s.totals.control;
            if (!io.finish(w,code,s.reply,code==Result::Done?s.bytes:0)) ++s.totals.stale;
            erase();
            if (code==Result::Fault) return fail(Failure::Transfer);
        }
        if ((s.turn&15)==1) io.report(s.totals);
        return live() && io.online();
    }
    void stop() {
        if (s.closing) return;
        s.closing=true;
        if (s.active) {
            io.report(s.totals);
            io.stop();
            for (unsigned port=1;port<=s.hub.ports;++port) if (s.ports[port].slot) {
                if (!tx.live(s.epoch) || !drop(port,false)) { fail(Failure::Lease);break; }
            }
            if (!restorePower(0) || s.power.raised) fail(Failure::Power);
        }
        erase();
        s.active=false;
    }
    unsigned count() const {return s.totals.online;}
    unsigned keyboardReports() const {return s.totals.keys;}
    unsigned mouseReports() const {return s.totals.mouse;}
    uint32_t switchesIssued() const {return s.power.issued;}
    uint32_t switchesPending() const {return s.power.raised;}
    const HubDetails &snapshot() const {return s.hub;}
    Failure failure() const {return s.error;}
};
} // namespace nx_usb::xhci::native
