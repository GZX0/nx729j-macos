// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dedicated, two-ended USB Ethernet for a trusted, direct PC cable.
// Independent of Wi-Fi, tethering and the character device. Link-local
// packets only. The peer cannot advertise a default router or DHCP lease.
#pragma once
#include "NxNcmBlock.h"

namespace nx_usb::ncm {
inline bool equal(const uint8_t *a,const uint8_t *b,unsigned n) {
    for (unsigned i=0;i<n;++i) if (a[i]!=b[i]) return false;
    return true;
}
inline bool zero(const uint8_t *a,unsigned n) {
    for (unsigned i=0;i<n;++i) if (a[i]) return false;
    return true;
}
inline unsigned word(const uint8_t *p) {return 256u*p[0]+p[1];}
inline bool local4(const uint8_t *p) {return word(p)==0xa9fe && p[2] && p[2]!=255;}
inline bool local6(const uint8_t *p) {return word(p)==0xfe80 && zero(p+2,6) && !zero(p+8,8);}

// The stack still verifies checksums. This is a link scope check only.
// Preserve ARP probes, DAD and neighbor discovery. Do not import a route
// from this cable or put Wi-Fi packets on it, including multicast traffic.
inline bool scoped(const uint8_t *p,unsigned n,bool toHost) {
    if (!p || n<14 || n>FrameSize) return false;
    const auto *src=toHost?Device:Peer,*dst=toHost?Peer:Device;
    if (!equal(p+6,src,6)) return false;
    const bool unicast=equal(p,dst,6);
    const auto *data=p+14;
    const auto len=n-14;
    switch (word(p+12)) {
    case 0x0806: { // ARP. Broadcast can include gratuitous replies.
        constexpr uint8_t all[]{255,255,255,255,255,255};
        if (len<28 || (!unicast && !equal(p,all,6)) || word(data)!=1 ||
            word(data+2)!=0x0800 || word(data+4)!=0x0604 ||
            !equal(data+8,src,6) || !local4(data+24)) return false;
        const auto op=word(data+6);
        return (op==1 || op==2) && (local4(data+14) || (op==1 && zero(data+14,4)));
    }
    case 0x0800: { // Scoped IPv4 unicast. RFC 3927 TTL is normally 255.
        if (len<20 || !unicast || data[0]!=0x45 || !data[8] ||
            !local4(data+12) || !local4(data+16) || (word(data+6)&0xbfff)) return false;
        const auto total=word(data+2);
        if (total<28 || total>len) return false;
        if (data[9]==1) return (data[20]==8 || !data[20]) && !data[21];
        if (data[9]==6) return total>=40 && (data[32]>>4)>=5 && 20u+4u*(data[32]>>4)<=total;
        return data[9]==17 && word(data+24)==total-20 && word(data+20)>68 && word(data+22)>68;
    }
    case 0x86dd: {
        if (len<40 || (data[0]>>4)!=6 || !data[7]) return false;
        const auto size=word(data+4);
        const auto *from=data+8,*to=data+24,*body=data+40;
        if (size<8 || size>len-40) return false;
        const bool regular=unicast && local6(from) && local6(to);
        if (data[6]==6) return regular && size>=20 && (body[12]>>4)>=5 && 4u*(body[12]>>4)<=size;
        if (data[6]==17) return regular && word(body+4)==size && word(body)>547 && word(body+2)>547;
        if (data[6]!=58 || body[1]) return false;
        if (body[0]==128 || body[0]==129) return regular;
        if ((body[0]!=135 && body[0]!=136) || size<24 || data[7]!=255 || !local6(body+8)) return false;
        const bool dad=body[0]==135 && zero(from,16);
        if (!local6(from) && !dad) return false;
        if (unicast) return regular;
        if (p[0]!=0x33 || p[1]!=0x33 || !equal(p+2,to+12,4) || word(to)!=0xff02) return false;
        if (body[0]==136) return zero(to+2,13) && to[15]==1;
        return zero(to+2,9) && to[11]==1 && to[12]==0xff && equal(to+13,body+21,3);
    }
    }
    return false;
}

// The two queue users are the sole gadget worker and the independent
// Ethernet driver. The callbacks below take only a short data lock. No
// BSD, IOKit, PMIC, DMA or USB operation runs while the lock is taken.
struct Sync {
    void *context=nullptr;
    void (*enter)(void *)=nullptr;
    void (*leave)(void *)=nullptr;
    void (*signal)(void *)=nullptr;
    bool valid() const {return context && enter && leave && signal;}
};
struct View {
    unsigned unit=0,bps=0,links=0,reason=0,delivered=0,noBuffer=0;
    unsigned rx=0,tx=0,framesIn=0,framesOut=0,blocked=0,full=0,cleared=0;
    bool ready=false,enabled=false,ended=false;
    bool active() const {return ready && enabled && !ended && !reason && bps;}
};
struct Packet {
    uint64_t epoch=0;
    uint16_t size=0;
    uint8_t bytes[FrameSize]{};
};
class Channel {
    // One length prefix per frame. Reserve a full additional prefix for
    // each possible datagram before arming a 16 KiB OUT transfer.
    struct Queue {
        static constexpr unsigned Size=32768;
        uint8_t bytes[Size]{};
        unsigned head=0,used=0,frames=0;
        unsigned room() const {return Size-used;}
        void push(const uint8_t *p,unsigned n) {
            unsigned end=head+used;
            bytes[end++%Size]=uint8_t(n);
            bytes[end++%Size]=uint8_t(n>>8);
            for (unsigned i=0;i<n;++i) bytes[end++%Size]=p[i];
            used+=2+n;
            ++frames;
        }
        unsigned pop(uint8_t *p,unsigned room) {
            if (used<2 || !p) return 0;
            const unsigned n=bytes[head]+256u*bytes[(head+1)%Size];
            if (n<14 || n>FrameSize || n+2>used || n>room) return 0;
            for (unsigned i=0;i<n;++i) p[i]=bytes[(head+i+2)%Size];
            head=(head+n+2)%Size;
            used-=n+2;
            --frames;
            return n;
        }
        void clear() {head=used=frames=0;}
    } toPc{},toStack{};
    Sync sync{};
    struct Hold {
        const Sync &s;
        explicit Hold(const Sync &arg):s(arg) {s.enter(s.context);}
        ~Hold() {s.leave(s.context);}
        Hold(const Hold &)=delete;
        Hold &operator=(const Hold &)=delete;
    };
    View v{};
    uint64_t epoch=1;
    void wake() {sync.signal(sync.context);}
    void flush() {
        v.cleared+=toPc.frames+toStack.frames;
        toPc.clear();toStack.clear();
        if (++epoch==0) {v.reason=99;v.ended=true;v.bps=0;}
        wake();
    }
public:
    static constexpr bool network=true;
    Channel()=default;
    Channel(const Channel &)=delete;
    Channel &operator=(const Channel &)=delete;
    bool prepare(const Sync &s) {
        if (sync.valid() || !s.valid()) return false;
        sync=s;
        return true;
    }
    bool prepared() const {return sync.valid();}
    bool attach(unsigned unit) {
        if (!prepared()) return false;
        Hold h(sync);
        if (v.ended || v.ready || !unit || unit>65535) return false;
        v.unit=unit;v.ready=true;wake();return true;
    }
    bool enable(bool value) {
        if (!prepared()) return false;
        Hold h(sync);
        if (v.ended) return !value;
        if (v.enabled!=value) {v.enabled=value;flush();}
        return true;
    }
    void shutdown(unsigned reason) {
        if (!prepared()) return;
        Hold h(sync);
        if (v.ended) return;
        v.reason=reason;v.enabled=false;v.ready=false;v.bps=0;v.ended=true;
        flush();
    }
    void stop() {shutdown(0);}
    View view() const {
        if (!prepared()) return {};
        Hold h(sync);return v;
    }
    bool lineOpen() const {return view().bps!=0;}
    bool inUse() const {return view().active();}
    // Called by the stack. An older frame being copied while the link
    // is reset must not become eligible again on the next alternate 1.
    uint64_t current() const {if (!prepared()) return 0;Hold h(sync);return v.active()?epoch:0;}
    bool output(uint64_t id,const uint8_t *p,unsigned n) {
        if (!prepared()) return false;
        const bool ok=scoped(p,n,true);
        Hold h(sync);
        if (!v.active() || id!=epoch) return false;
        if (!ok) {++v.blocked;return false;}
        if (n+2>toPc.room()) {++v.full;return false;}
        toPc.push(p,n);++v.framesOut;return true;
    }
    bool input(Packet &p) {
        if (!prepared()) return false;
        Hold h(sync);
        p.epoch=0;p.size=0;
        if (!v.active()) return false;
        const unsigned n=toStack.pop(p.bytes,sizeof p.bytes);
        if (!n) return false;
        p.epoch=epoch;p.size=uint16_t(n);
        ++v.framesIn;
        return true;
    }
    void submitted(uint64_t id,bool accepted) {
        if (!prepared()) return;
        Hold h(sync);
        if (id && id==epoch && v.active()) {
            if (accepted) ++v.delivered;
            else ++v.noBuffer;
        }
    }
    // Gadget HAL. Never make an ACM stream, even during USB reset.
    void lineState(unsigned,uint16_t) {}
    unsigned rxSpace(unsigned) const {return 0;}
    void rxData(unsigned,const uint8_t *,unsigned) {}
    unsigned txFill(unsigned,uint8_t *,unsigned) {return 0;}
    void netLink(bool up,uint32_t rate) {
        if (!prepared()) return;
        Hold h(sync);
        if (v.ended) return;
        if (up?(rate!=12000000 && rate!=480000000):rate!=0) {
            v.reason=98;v.bps=0;v.ended=true;v.enabled=v.ready=false;
        } else {v.bps=rate;++v.links;}
        flush();
    }
    unsigned netTxNext(uint8_t *p,unsigned n) {
        if (!prepared()) return 0;
        Hold h(sync);
        if (!v.active()) return 0;
        const auto size=toPc.pop(p,n);
        if (size) ++v.tx;
        return size;
    }
    unsigned netRxSpace() {
        if (!prepared()) return 0;
        Hold h(sync);
        return v.active() && toStack.room()>=BlockSize+2*FrameCount?BlockSize:0;
    }
    bool netRxFrame(const uint8_t *p,unsigned n) {
        if (!prepared()) return false;
        const bool ok=scoped(p,n,false);
        Hold h(sync);
        if (!v.active()) return false;
        if (!ok) {++v.blocked;return false;}
        if (n+2>toStack.room()) {++v.full;return false;}
        toStack.push(p,n);++v.rx;return true;
    }
    void netRxDone() {if (!prepared()) return;Hold h(sync);if (v.active() && toStack.used) wake();}
};
} // namespace nx_usb::ncm
