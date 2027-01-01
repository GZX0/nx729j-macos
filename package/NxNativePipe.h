// SPDX-License-Identifier: BSD-2-Clause-Patent
// Data-only bridge between IOUSBHostFamily and the USB2 owner. Nothing
// supplied by an IOService is a DMA pointer or a physical setup packet.
// Callers serialize this small mailbox. No I/O, callbacks or waits here.
#pragma once
#include <stdint.h>

namespace nx_usb::xhci::native {
enum : unsigned { MaxSlots=5, MaxBytes=512, Depth=32 };
enum class Result : uint8_t { Pending, Done, Unsupported, Gone, Fault, Limit, Cancel };

struct Input {
    uint8_t ep=0, interval=0;
    uint16_t packet=0;
    bool equal(const Input &o) const {
        return ep==o.ep && interval==o.interval && packet==o.packet;
    }
};
struct Route {
    uint64_t cookie=0; // never a slot number or a reusable USB address
    unsigned slot=0, port=0, speed=0, address=0;
    Input in[2]{};
    // Port uses actual xHC route order (first hop in the low
    // nibble). Only a second-tier device needs a parent cookie.
    uint64_t parent=0;
    bool hub=false;
    Input indicator{};
    unsigned keyboard=255;
    unsigned socket() const {return parent?port>>4:port;}
    bool below(const Route &r) const {
        return parent && parent==r.cookie && r.hub && (port&15)==r.port;
    }
    const Input *pipe(unsigned ep) const {
        if (ep && indicator.ep==ep) return &indicator;
        for (const auto &i:in) if (ep && i.ep==ep) return &i;
        return nullptr;
    }
    bool valid() const {
        if (!cookie || !slot || slot>MaxSlots || !address || address>127 ||
            speed<1 || speed>3 || port>255 || (slot==1?port || speed!=3 || hub:!(port&15)) ||
            ((port>15)!=bool(parent)) || (parent && (hub || parent>=cookie)) ||
            !in[0].ep || in[0].ep==in[1].ep || ((slot==1 || hub) && (speed!=3 || in[1].ep))) return false;
        if (keyboard!=255 && (slot==1 || hub || keyboard>=8)) return false;
        if (indicator.ep) {
            if (keyboard==255 || indicator.ep>15 || !indicator.packet ||
                indicator.packet>(speed==2?8u:64u) || !indicator.interval ||
                (speed==3 && indicator.interval>16)) return false;
        } else if (indicator.packet || indicator.interval) return false;
        for (const auto &p:in) {
            if (!p.ep) {
                if (p.packet || p.interval) return false;
            } else if (p.ep<0x81 || p.ep>0x8f || !p.interval ||
                (speed==3 && p.interval>16) || !p.packet ||
                p.packet>((slot==1 || hub)?1024u:speed==2?8u:64u)) return false;
        }
        return true;
    }
    // IOUSBHostFamily speed order differs from xHCI for LS / FS.
    unsigned appleSpeed() const { return speed==2?0:speed==1?1:speed==3?2:8; }
};
struct SetupPacket {
    uint8_t type=0, command=0;
    uint16_t value=0, index=0, length=0;
    bool empty() const {return !(type|command|value|index|length);}
    static SetupPacket read(const uint8_t *b) {
        return {b[0],b[1],uint16_t(b[2]|b[3]<<8),uint16_t(b[4]|b[5]<<8),
                uint16_t(b[6]|b[7]<<8)};
    }
};
struct Request {
    uint64_t cookie=0;
    unsigned ep=0,capacity=0;
    SetupPacket setup{};
    uint8_t lights=0;
    bool output() const {
        return ep?!(ep&128):setup.length && !(setup.type&128);
    }
    bool indicator(const Route &r) const {
        if (r.keyboard>=8 || capacity!=1 || lights>31) return false;
        return ep?(ep==r.indicator.ep && setup.empty()):
               (setup.type==0x21 && setup.command==9 && setup.value==0x200 &&
                setup.index==r.keyboard && setup.length==1);
    }
    bool valid(const Route &r) const {
        if (!cookie || r.cookie!=cookie || capacity>65535) return false;
        if (output()) return indicator(r);
        if (lights) return false;
        if (ep) return capacity && r.pipe(ep) && setup.empty();
        return setup.length<=capacity && (!setup.length || (setup.type&128));
    }
};
struct Work {
    uint64_t ticket=0;
    unsigned index=0;
    Request request{};
};
struct Reply {
    Result status=Result::Pending;
    unsigned bytes=0;
    uint8_t data[MaxBytes]{};
    void erase() {
        // May have contained key state. Do not retain it for diagnostics.
        auto *p=static_cast<volatile uint8_t *>(data);
        for (unsigned j=0;j<bytes;++j) p[j]=0;
        bytes=0;
        status=Result::Pending;
    }
};
class Mailbox {
    enum class State : uint8_t { Empty, Waiting, Taken, Ready };
    struct Cell {
        State state=State::Empty;
        uint64_t attempted=0;
        Work work{};
        Reply reply{};
    } cells[Depth]{};
    Route routes[MaxSlots]{};
    uint64_t seq=0,serial=0;
    bool running=false,closed=false;
    bool match(const Work &w) const {
        return w.index<Depth && w.ticket && cells[w.index].work.ticket==w.ticket;
    }
    void end(Cell &c,Result status) {
        c.reply.erase();
        c.reply.status=status;
        c.state=State::Ready;
    }
public:
    bool online() const {return running && !closed;}
    const Route *find(uint64_t cookie) const {
        if (online() && cookie) for (const auto &r:routes) if (r.cookie==cookie) return &r;
        return nullptr;
    }
    const Route *at(unsigned i) const {
        return i<MaxSlots && online() && routes[i].cookie?&routes[i]:nullptr;
    }
    bool publish(const Route &r) {
        if (closed || !r.valid() || r.cookie<=serial || (r.slot==1)==running) return false;
        const Route *via=r.parent?find(r.parent):nullptr;
        if (r.parent && (!via || !r.below(*via))) return false;
        for (const auto &old:routes) if (old.cookie &&
            (r.address==old.address || r.slot==old.slot || r.port==old.port || (r.hub && old.hub))) return false;
        serial=r.cookie;
        routes[r.slot-1]=r;
        running=true;
        return true;
    }
    bool remove(uint64_t cookie) {
        auto *r=find(cookie);
        if (!r || r->slot==1) return false;
        // A newly connected hub may reuse a port, slot and address.
        // Its children may never inherit an old parent's requests.
        for (const auto &other:routes) if (other.parent==cookie) return false;
        routes[r->slot-1]={};
        for (auto &c:cells)
            if (c.state!=State::Empty && c.work.request.cookie==cookie) end(c,Result::Gone);
        return true;
    }
    void stop() {
        if (closed) return;
        closed=true;
        for (auto &r:routes) r={};
        for (auto &c:cells) if (c.state!=State::Empty) end(c,Result::Gone);
    }
    // The owning IOKit objects and the delivery thread have to be
    // gone first. Keep ticket numbers strictly monotonic across cables.
    bool restart() {
        if (!closed || !running || count() || seq==UINT64_MAX) return false;
        for (auto &c:cells) {
            c.work={};
            c.attempted=0;
            c.reply.erase();
        }
        serial=0;
        running=closed=false;
        return true;
    }
    unsigned count() const {
        unsigned n=0;
        for (const auto &c:cells) if (c.state!=State::Empty) ++n;
        return n;
    }
    bool post(const Request &r,Work &out) {
        const auto *route=find(r.cookie);
        if (!route || !r.valid(*route) || seq==UINT64_MAX) return false;
        for (unsigned i=0;i<Depth;++i) if (cells[i].state==State::Empty) {
            auto &c=cells[i];
            out=c.work={++seq,i,r};
            c.attempted=0;
            c.state=State::Waiting;
            return true;
        }
        return false;
    }
    // Preserve order on each endpoint. A NAKed interrupt gets one poll
    // per turn and never blocks a later control request or another pipe.
    bool take(uint64_t turn,Work &out) {
        if (!turn || !online()) return false;
        Cell *choice=nullptr;
        for (auto &c:cells) {
            if (c.state!=State::Waiting || c.attempted==turn ||
                (choice && choice->work.ticket<c.work.ticket)) continue;
            bool older=false;
            for (const auto &p:cells)
                if ((p.state==State::Taken || p.state==State::Waiting) &&
                    p.work.ticket<c.work.ticket && p.work.request.cookie==c.work.request.cookie &&
                    p.work.request.ep==c.work.request.ep) { older=true;break; }
            if (!older) choice=&c;
        }
        if (!choice) return false;
        choice->state=State::Taken;
        choice->attempted=turn;
        out=choice->work;
        return true;
    }
    bool finish(const Work &w,Result status,const uint8_t *data,unsigned n) {
        if (!online() || !match(w)) return false;
        auto &c=cells[w.index];
        const auto &r=c.work.request;
        if (c.state!=State::Taken || n>MaxBytes || n>r.capacity ||
            (!r.ep && n>r.setup.length) || (n && (!data || status!=Result::Done))) return false;
        if (status==Result::Pending) { c.state=State::Waiting;return true; }
        end(c,status);
        for (unsigned i=0;i<n;++i) c.reply.data[i]=data[i];
        c.reply.bytes=n;
        return true;
    }
    // The completion worker only sees an index and a ticket before it
    // enters the destination work loop. Revalidate under the lock there.
    bool ready(Work &out) const {
        const Cell *choice=nullptr;
        for (const auto &c:cells) if (c.state==State::Ready &&
            (!choice || c.work.ticket<choice->work.ticket)) choice=&c;
        if (!choice) return false;
        out=choice->work;
        return true;
    }
    bool pop(const Work &w,Reply &out) {
        if (!match(w)) return false;
        auto &c=cells[w.index];
        if (c.state!=State::Ready) return false;
        out=c.reply;
        c.reply.erase();
        c.work={};
        c.state=State::Empty;
        return true;
    }
    bool cancel(const Work &w) {
        if (!match(w) || cells[w.index].state==State::Empty) return false;
        end(cells[w.index],Result::Cancel);
        return true;
    }
};
} // namespace nx_usb::xhci::native
