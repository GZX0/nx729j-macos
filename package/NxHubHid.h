// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB 2.0 ch. 9 & 11, HID 1.11 ch. 7 and Appendix B. A direct
// LS/FS root function or a configured HS hub, optionally containing one
// additional self-powered HS hub with its own transaction translator.
// The existing address-only Probe is NOT a transport for this session.
#pragma once
#include "NxHubConfig.h"
#include "NxHidPointer.h"
#include <stddef.h>

namespace nx_usb::xhci::hid {
enum : unsigned { Keyboard=1, Mouse=2, Wheel=4, Full=1, Low=2, High=3 };
struct Endpoint {
    unsigned interface=0, protocol=0, address=0, packet=0, interval=0, reportBytes=0;
};
struct Device {
    static constexpr unsigned maxBytes=512;
    unsigned number=0, maxMa=0, count=0;
    Endpoint endpoints[2]{};
    static bool packet(unsigned speed,unsigned size) {
        if (speed==High) return size==64;
        if (speed==Low) return size==8;
        return speed==Full && (size==8 || size==16 || size==32 || size==64);
    }
    static unsigned bytes(const uint8_t (&h)[9]) {
        unsigned n=HubConfig::le16(h+2);
        return h[0]==9 && h[1]==2 && n>=34 && n<=maxBytes && h[4] && h[4]<=8 &&
               h[5] && (h[7]&0x9f)==0x80 && h[8]<=250 ? n:0;
    }
    // A boot keyboard and mouse may share a receiver. Validate the whole
    // configuration, including unused endpoint addresses and bMaxPower.
    // Never allocate a pipe or send class requests to auxiliary interfaces.
    static bool parse(const uint8_t (&header)[9],const uint8_t *p,unsigned n,
                      unsigned speed,Device &out) {
        out={};
        if (!p || !n || n!=bytes(header) || speed<Full || speed>High) return false;
        for (unsigned j=0;j<9;++j) if (header[j]!=p[j]) return false;
        Device dev{};
        dev.number=p[5]; dev.maxMa=2u*p[8];
        unsigned pos=9,interfaces=0,protocols=0;
        unsigned grouped=0,next=0;
        uint32_t addresses=0;
        for (unsigned j=0;j<header[4];++j) {
            // USB 2.0 IAD ECN. Accept a contiguous HID function only.
            // The association does not confer boot protocol on a member.
            if (n-pos>=2 && p[pos+1]==0x0b) {
                const auto *a=p+pos;
                if (grouped || n-pos<8 || a[0]!=8 || a[3]<2 ||
                    a[2]+a[3]>header[4] || j+a[3]>header[4] ||
                    a[4]!=3 || a[5] || a[6]) return false;
                next=a[2]; grouped=a[3]; pos+=8;
            }
            if (n-pos<9) return false;
            const auto *i=p+pos;
            // Some receivers expose a separate vendor interrupt pair.
            // Allow no class descriptors, alternates, bulk or isochronous
            // endpoints on this sibling. SET_CONFIGURATION is device-wide.
            const bool vendor=i[5]==0xff;
            if (i[0]!=9 || i[1]!=4 || i[2]>=header[4] || (interfaces&(1u<<i[2])) ||
                i[3] || !i[4] || i[4]>2) return false;
            if (grouped) {
                if (vendor || i[2]!=next) return false;
                ++next; --grouped;
            }
            interfaces|=1u<<i[2]; pos+=9;
            unsigned reportBytes=0;
            if (!vendor) {
                if (i[5]!=3 || i[6]>1 || (i[6] && i[7]!=Keyboard && i[7]!=Mouse) ||
                    n-pos<9) return false;
                const auto *h=p+pos;
                if (h[1]!=0x21 || h[0]>n-pos || h[0]!=6+3*h[5] || !h[5] ||
                    h[6]!=0x22 || !HubConfig::le16(h+7)) return false;
                if (i[6] && i[7]==Mouse) reportBytes=HubConfig::le16(h+7);
                pos+=h[0];
            }
            Endpoint input{};
            for (unsigned k=0;k<i[4];++k) {
                if (n-pos<7) return false;
                const auto *e=p+pos;
                const unsigned mps=HubConfig::le16(e+4),id=e[2]&15;
                const bool in=e[2]&128;
                const auto bit=1u<<(id+(in?16:0));
                if (e[0]!=7 || e[1]!=5 || (e[2]&0x70) || !id || e[3]!=3 ||
                    (addresses&bit) || !mps || mps>(speed==Low?8u:64u) ||
                    !e[6] || (speed==High && e[6]>16)) return false;
                addresses|=bit;
                if (in) {
                    if (input.address) return false;
                    input={i[2],i[7],e[2],mps,e[6],reportBytes};
                }
                pos+=7;
            }
            if (vendor) {
                if (!input.address) return false;
                continue;
            }
            if (!i[6]) continue;
            if ((protocols&(1u<<i[7])) || dev.count>=2 ||
                input.packet<(i[7]==Keyboard?8u:3u)) return false;
            protocols|=1u<<i[7]; dev.endpoints[dev.count++]=input;
        }
        if (pos!=n || !dev.count) return false;
        out=dev; return true;
    }
};

enum class Failure { None, Lease, Clock, Hub, Power, Reset, Transfer, Slot, Input, Unsupported };
// Only the transport can identify an exact outstanding interrupt IN TD.
// A USB Transaction Error is not itself proof that the plug was removed.
constexpr int lostTransfer=-2;

// One serialized worker. Its owner keeps the controller and hub configured
// and independently verifies VBUS, protection, load and the current insertion.
// live(generation) must include that grant, not just a cached CC indication.
// Each transfer must also enforce it in the transport. control() checks exact
// IN lengths. address() reserves a fresh slot with EP0=8 (64 at HS) and
// sets the root, validated route and nearest TT. packet() updates EP0.
// branch() parks a hub endpoint, translator() installs the checked TT.
// configure() reserves the declared load and interrupt endpoints before
// SET_CONFIGURATION. interrupt() never blocks: pending=0, failure<0, else
// returns a completed report length. A quarantined slot may only be retired
// after the parent hub independently confirms the removal. No retries or
// reuse of DMA before Disable Slot completion, even after revocation.
// No phone VBUS or role changes. Only an explicit switched-hub grant
// permits class PORT_POWER on a self-powered, per-port protected hub.
template<class Transport,class Sink>
class Session {
    enum class State : uint8_t { Empty, Debounce, Resetting, Recovery, Addressed, Online, Hub, Ignored };
    static constexpr unsigned maxPorts=15, maxChildren=4, tier=16;
    // Only addressed functions consume descriptor storage. Keep debounce
    // timers for all sockets without allocating 30 copies of the context.
    struct Node {
        unsigned slot=0;
        Device device{};
        Pointer pointer{};
        unsigned format(const Endpoint &ep) const {
            return ep.protocol==Mouse && pointer.active()?unsigned(Wheel):ep.protocol;
        }
    };
    struct Port {
        uint64_t since=0;
        Node *node=nullptr;
        uint8_t slot=0,speed=0,attached=0;
        State state=State::Empty;
    };
    struct Branch {
        HubDetails hub{};
        unsigned upstream=0,slot=0,config=0;
        uint64_t since=0;
    } fork{};
    Transport &bus;
    Sink &sink;
    Node nodes[maxChildren]{};
    Port ports[tier+maxPorts]{};
    HubDetails hub{};
    unsigned forkSeen=0,forkInputs=0,extraMice=0;
    struct Outlets {
        uint64_t stamp=0;
        bool considered=false,waiting=false,timing=false;
    } primarySwitch{},secondarySwitch{};
    bool switches=false,closing=false;
    uint32_t issued=0,raised=0;
    static unsigned socket(unsigned id) { return id>tier?id-tier:id; }
    unsigned through(unsigned id) const { return id>tier?fork.slot:parent; }
    bool reserve(Port &p,unsigned slot) {
        if (!slot || slot>255 || slot==parent || p.node) return fail(Failure::Slot);
        for (const auto &n:nodes) if (n.slot==slot) return fail(Failure::Slot);
        for (auto &n:nodes) if (!n.slot) {
            n.slot=slot; p.slot=uint8_t(slot); p.node=&n;
            return true;
        }
        return fail(Failure::Slot);
    }
    uint64_t epoch=0,last=0,scan=0,checked=0;
    unsigned parent=0,root=0,resetting=0,total=0,children=0,selection=0;
    unsigned keyReports=0,pointerReports=0;
    bool active=false,started=false,scanned=false,selfPowered=false;
    bool direct=false;
    Failure error=Failure::None;
    uint8_t body[Device::maxBytes]{};

    bool fail(Failure why) { if (error==Failure::None) error=why; return false; }
    bool live() { return (active && bus.live(epoch)) || fail(Failure::Lease); }
    bool tx(unsigned slot,unsigned type,unsigned req,unsigned value,unsigned index,
            uint8_t *p=nullptr,unsigned n=0) {
        if (!live()) return false;
        return bus.control(slot,type,req,value,index,p,n) ? live() : fail(Failure::Transfer);
    }
    bool health(unsigned id=1) {
        uint8_t s[4]{};
        if (!tx(through(id),0xa0,0,0,0,s,4)) return false;
        return !(s[0]|s[1]|s[2]|s[3]) || fail(Failure::Power);
    }
    // Standard device status and the actual configuration complement the
    // hub-class change latches. Never infer a live supply from the descriptor.
    bool boundary(unsigned id=1) {
        uint8_t state[2]{},cfg=0;
        if (!tx(through(id),0x80,0,0,0,state,2)) return false;
        if (state[1] || (state[0]&0xfc) || bool(state[0]&1)!=(id>tier || selfPowered))
            return fail(Failure::Power);
        if (!tx(through(id),0x80,8,0,0,&cfg,1)) return false;
        return cfg==(id>tier?fork.config:selection) || fail(Failure::Hub);
    }
    bool status(unsigned id,unsigned &bits,unsigned &change) {
        uint8_t s[4]{};
        if (!tx(through(id),0xa3,0,0,socket(id),s,4)) return false;
        bits=HubConfig::le16(s); change=HubConfig::le16(s+2);
        auto state=(id>tier?fork.hub:hub).port(socket(id),High,bits|(change<<16));
        if (state==HubDetails::State::Fault) return fail(Failure::Power);
        if (state!=HubDetails::State::Ok || (bits&0x1800) || (change&0x24)) return fail(Failure::Hub);
        return true;
    }
    static unsigned speed(unsigned bits) {
        return bits&0x200 ? Low : bits&0x400 ? High : Full;
    }
    static bool usable(unsigned bits) { return (bits&0x117)==0x103; }
    void discard(unsigned id,bool removed=false) {
        Port &p=ports[id-1];
        uint8_t up[8]{};
        for (unsigned j=0;j<p.attached;++j) {
            unsigned proto=p.node->format(p.node->device.endpoints[j]);
            (void)sink.report(epoch,id,proto,up,proto==Keyboard?8u:proto==Wheel?4u:3u);
            sink.detach(epoch,id,proto);
            --total;
        }
        if (p.slot && !direct) { bus.close(p.slot,removed); --children; }
        if (p.node) *p.node={};
        p={};
        if (resetting==id) resetting=0;
    }
    void retire(unsigned id,bool removed=false) {
        if (id==fork.upstream) {
            // Lost upstream identity. Never send CLEAR_FEATURE to a
            // replacement hub or reapply an old grant after reconnection.
            if (raised&0xfffe0000u) fail(Failure::Power);
            for (unsigned j=1;j<=fork.hub.ports;++j) discard(tier+j,removed);
            fork={}; secondarySwitch={};
        }
        discard(id,removed);
    }
    bool feature(unsigned id,unsigned req,unsigned value) {
        return tx(through(id),0x23,req,value,socket(id));
    }
    bool bridgeHeld() {
        unsigned bits,change;
        return (fork.slot && status(fork.upstream,bits,change) && !change && usable(bits) &&
            speed(bits)==High) || fail(Failure::Hub);
    }
    bool stableHub(unsigned base) {
        return (!base || bridgeHeld()) && boundary(base+1) && health(base+1);
    }
    // A downstream unplug can complete an interrupt with CC=4 before the
    // regular 100 ms scan, during GET_STATUS, or even during Disable Slot.
    // Qualify the route while it still belongs to the old child. Never infer
    // removal from an error, a disabled but attached socket or loss of power.
    bool withdraw(unsigned id,unsigned bits,unsigned change,bool required=false) {
        const auto state=ports[id-1].state;
        const bool gone=(state==State::Online || state==State::Hub) &&
            bits==0x100 && (change==1 || change==3);
        if (gone) {
            unsigned b,c;
            if (!stableHub(0) || (id>tier && !stableHub(tier)) ||
                !status(id,b,c) || b!=bits || c!=change || (id>tier && !bridgeHeld()))
                return fail(Failure::Hub);
        } else if (required) return fail(Failure::Transfer);
        retire(id,gone);
        return error==Failure::None && live();
    }
    bool lost(unsigned id) {
        if (direct || closing) return fail(Failure::Transfer);
        unsigned bits,change;
        if (id>tier) {
            // Check the route first. A removed branch can no longer answer
            // a control transfer. Release all its descendants, child first.
            if (!fork.slot || !status(fork.upstream,bits,change)) return fail(Failure::Hub);
            if (change || !usable(bits) || speed(bits)!=High)
                return withdraw(fork.upstream,bits,change,true);
        }
        return status(id,bits,change) && withdraw(id,bits,change,true);
    }
    // No silent request for power. The grant applies to this insertion
    // only. Neither an always-on hub nor a gang switch qualifies. Check
    // every socket for a fault before affecting any socket on that hub.
    bool prepareOutlets(Outlets &s,unsigned base,HubDetails &h,uint64_t now) {
        if (!switches || !selfPowered || direct || h.power!=HubDetails::Control::Individual ||
            h.protection!=HubDetails::Control::Individual) return true;
        if (!s.considered) {
            s.considered=true;
            if (!stableHub(base)) return false;
            uint32_t off=0;
            for (unsigned j=1;j<=h.ports;++j) {
                unsigned b,c;
                if (!status(base+j,b,c)) return false;
                if (b&0x100) continue;
                if (b || c) return fail(Failure::Power);
                off|=1u<<(base+j);
            }
            for (unsigned j=1;j<=h.ports;++j) {
                const auto id=base+j,bit=1u<<id;
                if (!(off&bit)) continue;
                unsigned b,c;
                if ((issued&bit) || !stableHub(base) || !status(id,b,c) || b || c || !live())
                    return fail(Failure::Power);
                // An ambiguous completion is not permission to retry.
                issued|=bit; raised|=bit;
                if (!bus.outlet(through(id),j,true) || !live()) return fail(Failure::Transfer);
                s.waiting=true;
            }
            return true;
        }
        if (!s.waiting) return true;
        // Start the timer after the last SET_FEATURE completion. The
        // caller continues checking the upstream lease while we wait.
        if (!s.timing) { s.stamp=now; s.timing=true; return true; }
        if (now-s.stamp<(h.powerGoodMs<20?20:h.powerGoodMs)) return true;
        if (!stableHub(base)) return false;
        for (unsigned j=1;j<=h.ports;++j) {
            unsigned b,c;
            if (!status(base+j,b,c) || !(b&0x100)) return fail(Failure::Power);
        }
        s.waiting=false;
        return true;
    }
    bool restoreOutlets(unsigned base,const HubDetails &h) {
        const uint32_t mask=base?0xfffe0000u:0xfffeu;
        if (!(raised&mask)) return true;
        auto &s=base?secondarySwitch:primarySwitch;
        if (s.waiting) return fail(Failure::Power);
        for (unsigned j=h.ports;j;--j) {
            const auto id=base+j,bit=1u<<id;
            if (!(raised&bit)) continue;
            unsigned b,c;
            if (!stableHub(base) || !status(id,b,c) || c || !(b&0x100) || (b&0x1c) || !live())
                return fail(Failure::Power);
            if (!bus.outlet(through(id),j,false) || !live() || !status(id,b,c) || (b&0x100))
                return fail(Failure::Power);
            raised&=~bit;
        }
        return !(raised&mask) || fail(Failure::Power);
    }
    bool isolate(unsigned id) {
        if (direct) return fail(Failure::Unsupported);
        // A disabled port cannot answer a later address assigned to another
        // device. Never clear power or change the hub's selected alternate.
        unsigned bits,change;
        if (!status(id,bits,change)) return false;
        if (change || !usable(bits) || !feature(id,1,1)) return fail(Failure::Hub);
        retire(id);
        ports[id-1].state=State::Ignored;
        return true;
    }
    // Only a self-powered HS hub on an independently self-powered HS
    // dock may become the second tier. Its alternate remains at zero.
    // Never change Type-C policy. Outlet authorization is independent.
    bool addBranch(unsigned id,unsigned protocol,const uint8_t (&cfg)[9]) {
        auto &p=ports[id-1];
        const auto slot=p.slot;
        if (direct || !selfPowered || fork.slot || id>maxPorts || p.speed!=High ||
            (protocol!=1 && protocol!=2)) return isolate(id);
        const auto n=HubConfig::size(cfg,High,protocol);
        if (!n) return isolate(id);
        if (!tx(slot,0x80,6,0x200,0,body,n)) return false;
        HubConfig c;
        if (!HubConfig::parse(cfg,body,n,High,protocol,c) || !c.selfPowered || c.maxMa>100)
            return isolate(id);
        uint8_t state[2]{},old=255;
        if (!tx(slot,0x80,8,0,0,&old,1) || old || !tx(slot,0x80,0,0,0,state,2))
            return fail(Failure::Transfer);
        if (state[0]!=1 || state[1]) return isolate(id);
        if (!live() || !bus.branch(slot,c) || !live()) return fail(Failure::Slot);
        fork.slot=slot; fork.upstream=id; fork.config=c.number;
        if (!bridgeHeld() || !tx(slot,0,9,c.number,0) || !boundary(tier+1)) return false;
        uint8_t header[9]{};
        if (!tx(slot,0xa0,6,0x2900,0,header,9)) return false;
        const auto count=HubDetails::size(header,9,High);
        if (count<9 || count>11 || header[2]>maxPorts) return fail(Failure::Hub);
        if (count!=9) {
            if (!tx(slot,0xa0,6,0x2900,0,body,count)) return false;
            for (unsigned k=0;k<9;++k) if (body[k]!=header[k]) return fail(Failure::Hub);
        }
        if (!HubDetails::parse(count==9?header:body,count,High,c,fork.hub) ||
            !fork.hub.ttBits || fork.hub.controllerMa>100) return fail(Failure::Hub);
        if (!health(tier+1) || !bridgeHeld() || !live() ||
            !bus.translator(slot,fork.hub) || !live()) return fail(Failure::Slot);
        p.state=State::Hub;
        fork.since=last;
        forkSeen=fork.hub.ports;
        return true;
    }
    template<class Bind>
    bool identify(unsigned id,Bind bind) {
        auto &p=ports[id-1];
        const auto slot=p.slot;
        uint8_t head[8]{},identity[18]{},config[9]{};
        if (!tx(slot,0x80,6,0x100,0,head,sizeof head)) return false;
        const bool more=!direct && id<=maxPorts && !fork.slot && selfPowered && p.speed==High &&
            head[4]==9 && head[5]<=1 && (head[6]==1 || head[6]==2);
        if (head[0]!=18 || head[1]!=1 || !Device::packet(p.speed,head[7]) ||
            (head[4] && !more && !(head[4]==0xef && head[5]==2 && head[6]==1))) return isolate(id);
        if (p.speed==Full && head[7]!=8 &&
            (!live() || !bus.packet(slot,head[7]) || !live())) return fail(Failure::Slot);
        if (!tx(slot,0x80,6,0x100,0,identity,sizeof identity)) return false;
        for (unsigned j=0;j<sizeof head;++j) if (head[j]!=identity[j]) return fail(Failure::Transfer);
        if (identity[17]!=1) return isolate(id);
        if (direct) {
            const unsigned vid=HubConfig::le16(identity+8),pid=HubConfig::le16(identity+10);
            if (!vid || vid==0xffff || !pid || pid==0xffff) return fail(Failure::Unsupported);
            if (!bind(vid|(pid<<16))) return fail(Failure::Power);
            uint8_t old=255;
            if (!tx(slot,0x80,8,0,0,&old,1) || old) return fail(Failure::Transfer);
        }
        if (!tx(slot,0x80,6,0x200,0,config,sizeof config)) return false;
        if (more) return addBranch(id,head[6],config);
        unsigned n=Device::bytes(config);
        if (!n) return isolate(id);
        if (!tx(slot,0x80,6,0x200,0,body,n)) return false;
        auto &dev=p.node->device;
        if (!Device::parse(config,body,n,p.speed,dev)) return isolate(id);
        if ((direct || id>tier) && dev.maxMa>100) return fail(Failure::Power);
        if (!live() || !bus.configure(slot,dev.endpoints,dev.count,dev.maxMa) || !live())
            return fail(Failure::Slot);
        if (!tx(slot,0,9,dev.number,0)) return false;
        uint8_t selected=0;
        if (!tx(slot,0x80,8,0,0,&selected,1) || selected!=dev.number) return fail(Failure::Transfer);
        for (unsigned j=0;j<dev.count;++j) {
            const auto &ep=dev.endpoints[j];
            bool useReport=false;
            if (ep.protocol==Mouse && Pointer::candidate(ep.reportBytes,ep.packet)) {
                static_assert(Pointer::maxBytes<=Device::maxBytes,"bounded descriptor scratch");
                if (!tx(slot,0x81,6,0x2200,ep.interface,body,ep.reportBytes)) return false;
                useReport=p.node->pointer.parse(body,ep.reportBytes,ep.packet);
            }
            if (!tx(slot,0x21,0x0b,unsigned(useReport),ep.interface)) return false;
        }
        if (!direct) {
            unsigned bits,change;
            if ((id>tier && !bridgeHeld()) || !health(id) || !status(id,bits,change)) return false;
            if (!usable(bits) || change || speed(bits)!=p.speed) return fail(Failure::Hub);
        } else selection=selected;
        for (unsigned j=0;j<dev.count;++j) {
            if (!live() || !sink.attach(epoch,id,p.node->format(dev.endpoints[j]))) return fail(Failure::Input);
            if (id>tier && forkInputs<UINT32_MAX) ++forkInputs;
            if (p.node->format(dev.endpoints[j])==Wheel && extraMice<UINT32_MAX) ++extraMice;
            ++p.attached; ++total;
        }
        p.state=State::Online;
        return live();
    }
    bool inspect(unsigned id,uint64_t now) {
        Port &p=ports[id-1];
        unsigned bits,change;
        if (!status(id,bits,change)) return false;
        if (change&1 || !(bits&1)) {
            if (!withdraw(id,bits,change)) return false;
            if ((change&1) && !feature(id,1,16)) return false;
            if ((change&2) && !feature(id,1,17)) return false;
            if ((change&16) && !feature(id,1,20)) return false;
            // A new connection must still be stable for 100 ms.
            if (bits&1) { p.state=State::Debounce; p.since=now; }
            return true;
        }
        if (p.state==State::Ignored) return !(bits&2) || fail(Failure::Hub);
        if (!(bits&0x100) || (bits&4)) return fail(Failure::Power);
        if ((change&2) && !feature(id,1,17)) return false;
        switch (p.state) {
        case State::Empty:
            if ((change&16) && !feature(id,1,20)) return false;
            if (bits&16) return fail(Failure::Reset);
            p.state=State::Debounce; p.since=now; return true;
        case State::Debounce:
            if (change || (bits&16)) return fail(Failure::Reset);
            if (now-p.since<100 || resetting || children>=maxChildren) return true;
            if (!feature(id,3,4)) return false;
            resetting=id; p.state=State::Resetting; p.since=now; return true;
        case State::Resetting:
            if (now-p.since>500) return fail(Failure::Reset);
            if ((bits&16) || !(change&16)) return true;
            if (!usable(bits) || !feature(id,1,20)) return fail(Failure::Reset);
            p.speed=speed(bits); p.state=State::Recovery; p.since=now; return true;
        case State::Recovery: {
            if (!usable(bits) || change || p.speed!=speed(bits)) return fail(Failure::Reset);
            if (now-p.since<10) return true;
            if (!live()) return false;
            if (id>tier && !bridgeHeld()) return false;
            const auto slot=bus.address(through(id),root,socket(id),p.speed,(id>tier?fork.hub:hub).ttBits);
            if (!reserve(p,slot)) return false;
            ++children;
            p.state=State::Addressed; p.since=now; resetting=0;
            return live();
        }
        case State::Addressed:
            if (!usable(bits) || change || p.speed!=speed(bits)) return fail(Failure::Hub);
            // USB 2.0 9.2.6.3: leave at least 2 ms after SET_ADDRESS.
            return now-p.since<2 || identify(id,[](unsigned){return false;});
        case State::Online: case State::Hub:
            return (usable(bits) && !change && p.speed==speed(bits)) || fail(Failure::Hub);
        case State::Ignored: break;
        }
        return fail(Failure::Hub);
    }
    bool inputs(unsigned id) {
        auto &p=ports[id-1];
        for (unsigned j=0;j<p.attached;++j) {
            const auto &ep=p.node->device.endpoints[j];
            uint8_t data[64]{};
            if (!live()) return false;
            int n=bus.interrupt(p.slot,ep,data,sizeof data);
            if (!live()) return false;
            if (n==lostTransfer) return lost(id);
            if (!n) continue;
            unsigned size=ep.protocol==Keyboard?8u:3u;
            if (n<0 || unsigned(n)<size || unsigned(n)>ep.packet || (ep.protocol==Keyboard && n!=8))
                return fail(Failure::Transfer);
            // Reject a queued report after a disconnect or reconnect, even
            // if the hub has not signalled its change bitmap to the owner.
            if (!direct) {
                unsigned bits,change;
                if (!status(id,bits,change)) return false;
                if ((change&1) || !(bits&1)) return withdraw(id,bits,change);
                if (change || !usable(bits) || speed(bits)!=p.speed) return fail(Failure::Hub);
                if (id>tier && !bridgeHeld()) return false;
                // EP0 waits can also drain a failed transfer for the other
                // endpoint of a composite receiver. Do not forward this TD.
                if (bus.quarantined(p.slot)) return lost(id);
            }
            bool rollover=false;
            if (ep.protocol==Keyboard) {
                if (data[1]) return fail(Failure::Input);
                for (unsigned k=2;k<8;++k) if (data[k] && data[k]<4) {
                    rollover=true;
                    for (unsigned i=0;i<8;++i) data[i]=0;
                    break;
                }
            } else if (p.node->pointer.active()) {
                uint8_t frame[4]{};
                if (!p.node->pointer.decode(data,unsigned(n),frame)) return fail(Failure::Input);
                for (unsigned k=0;k<4;++k) data[k]=frame[k];
                size=4;
            } else data[0]&=7;
            if (!live() || !sink.report(epoch,id,p.node->format(ep),data,size)) return fail(Failure::Input);
            // Count successfully delivered device reports only. Never log
            // bytes, synthetic releases on detach or rollover recovery.
            auto &reports=ep.protocol==Keyboard?keyReports:pointerReports;
            if (!rollover && reports!=UINT32_MAX) ++reports;
        }
        return true;
    }
public:
    static void *operator new(size_t,void *memory) noexcept {return memory;}
    Session(Transport &transport,Sink &input,bool allow=false):bus(transport),sink(input),switches(allow) {}
    Session(const Session &)=delete;
    Session &operator=(const Session &)=delete;
    bool start(uint64_t generation,unsigned hubSlot,unsigned rootPort,
               const HubConfig &cfg,const HubDetails &details) {
        if (started || !generation || !hubSlot || hubSlot>255 || !rootPort || rootPort>255 ||
            (switches && !cfg.selfPowered) ||
            !details.ports || details.ports>maxPorts || !details.ttBits || details.ttBits>32 ||
            details.ttBits%8 || !cfg.number || cfg.number>255 || cfg.protocol<1 || cfg.protocol>2 ||
            cfg.payload<1u+details.ports/8 || cfg.payload>cfg.packet) return false;
        epoch=generation; parent=hubSlot; root=rootPort; hub=details;
        selection=cfg.number; selfPowered=cfg.selfPowered;
        started=active=true;
        if (!boundary() || !health()) { stop(); return false; }
        return true;
    }
    // Input index 1 identifies the only root function to the sink. It is
    // never used as a downstream port. The transport checks the real
    // PORTSC before and after every transfer and every delivered report.
    template<class Bind> bool startRoot(uint64_t generation,unsigned speed,Bind bind) {
        if (started || switches || !generation || (speed!=Low && speed!=Full)) return false;
        epoch=generation;
        started=active=direct=true;
        if (!reserve(ports[0],1)) { stop(); return false; }
        ports[0].speed=speed;
        if (!identify(1,bind)) { stop(); return false; }
        return true;
    }
    unsigned configuration() const { return selection; }
    unsigned rootMa() const { return direct && ports[0].node?ports[0].node->device.maxMa:0; }
    bool poll(uint64_t nowMs) {
        if (!active || closing) return false;
        if (nowMs<last) fail(Failure::Clock);
        if (error!=Failure::None || !live()) { stop(); return false; }
        last=nowMs;
        if (direct) {
            if (nowMs-checked>=100) {
                uint8_t cfg=0;
                if (!tx(1,0x80,8,0,0,&cfg,1) || cfg!=selection) {
                    fail(Failure::Transfer); stop(); return false;
                }
                checked=nowMs;
            }
            if (!inputs(1) || !live()) { stop(); return false; }
            return true;
        }
        if (nowMs-checked>=100) {
            if (!boundary()) { stop(); return false; }
            checked=nowMs;
        }
        // Avoid continuous EP0 traffic while idle. Transfers still consult
        // the per-port change latch before any report reaches the sink.
        unsigned interval=primarySwitch.waiting || secondarySwitch.waiting ? 10 : 100;
        for (const auto &p:ports) {
            auto state=p.state;
            if (state!=State::Empty && state!=State::Online && state!=State::Ignored &&
                state!=State::Hub) interval=10;
        }
        if (fork.slot && nowMs-fork.since<=fork.hub.powerGoodMs+100u) interval=10;
        if (!scanned || nowMs-scan>=interval) {
            scanned=true; scan=nowMs;
            if (!health() || !prepareOutlets(primarySwitch,0,hub,nowMs)) { stop(); return false; }
            if (primarySwitch.waiting) return true;
            for (unsigned id=1;id<=hub.ports;++id)
                if (!inspect(id,nowMs) || error!=Failure::None) { stop(); return false; }
            if (fork.slot && nowMs-fork.since>=fork.hub.powerGoodMs) {
                if (!stableHub(tier) || !prepareOutlets(secondarySwitch,tier,fork.hub,nowMs)) {
                    stop(); return false;
                }
                if (!secondarySwitch.waiting) {
                    for (unsigned j=1;j<=fork.hub.ports;++j)
                        if (!inspect(tier+j,nowMs)) { stop(); return false; }
                }
            }
        }
        for (unsigned id=1;id<=tier+maxPorts;++id)
            if (ports[id-1].state==State::Online && !inputs(id)) { stop(); return false; }
        if (!live()) { stop(); return false; }
        return true;
    }
    void stop() {
        if (!active || closing) return;
        closing=true;
        if (direct) retire(1);
        else {
            if (fork.slot) {
                for (unsigned j=1;j<=fork.hub.ports;++j) discard(tier+j);
                if (error==Failure::None) (void)restoreOutlets(tier,fork.hub);
                fork={};
            }
            for (unsigned id=1;id<=hub.ports;++id) retire(id);
            if (error==Failure::None) (void)restoreOutlets(0,hub);
        }
        active=false;
    }
    bool running() const { return active && !closing; }
    unsigned count() const { return total; }
    // Let an explicitly renewed, self-powered hub wait briefly for
    // its first keyboard. Only a fully scanned, powered, removable
    // socket counts. Neither an internal function nor a half-complete
    // reset is a reason to retain the controller past the short test.
    bool waitingForInput() const {
        if (!running() || direct || !selfPowered || total || !scanned || resetting ||
            primarySwitch.waiting || secondarySwitch.waiting || error!=Failure::None) return false;
        for (const auto &p:ports)
            if (p.state!=State::Empty && p.state!=State::Ignored && p.state!=State::Hub) return false;
        const auto freePort=[](const HubDetails &h) {
            return (h.powered & ~(h.connected|h.enabled|h.changed|h.fixed))!=0;
        };
        return freePort(hub) || (fork.slot && freePort(fork.hub));
    }
    uint32_t switchesIssued() const { return issued; }
    uint32_t switchesPending() const { return raised; }
    unsigned secondaryPorts() const { return forkSeen; }
    unsigned secondaryInputs() const { return forkInputs; }
    unsigned wheels() const { return extraMice; }
    const HubDetails &snapshot() const { return hub; }
    unsigned keyboardReports() const { return keyReports; }
    unsigned mouseReports() const { return pointerReports; }
    Failure failure() const { return error; }
};
} // namespace nx_usb::xhci::hid
