// SPDX-License-Identifier: BSD-2-Clause-Patent
// One external IOMobileFramebufferLegacy client, one authorized DPTX0
// worker, one outstanding swap. No MMIO, user input or physical addresses
// in this interface. The sole producer runs on the display work loop.
#pragma once
#include "NxDpMode.h"
namespace nx_desk {
enum Stage : unsigned { Absent, Publishing, Showing, Quiescing, Disconnected, Pinned };
struct Frame {
    unsigned index=0,stride=0;
    uint32_t address() const {return nx_dp_mode::window(index);}
    bool valid(unsigned w,unsigned h) const {
        return ((index>=4 && index<=6) || (index==7 && stride==w*4)) &&
               (stride&63)==0 && stride<=16384 && nx_dp_mode::frame(w,h,address(),stride);
    }
};
struct View {
    unsigned state=0,gen=0,width=0,height=0,hz=0,lanes=0;
    unsigned offers=0,shown=0,blanks=0,rejects=0,frames=0,client=0,checks=0,images=0;
    bool detached=false;
};
class Portal {
    // Only immutable geometry and receiver identity cross to IOMFB.
    // Never publish identity or pixel data via the status interface.
    unsigned stage=Absent,gen=0,lanes=0,length=0;
    unsigned seq=0,ack=0,blanks=0,rejects=0,frames=0,client=0,checks=0;
    unsigned offline=0,failed=0,images=0;
    Frame next{};
    ShengDpTiming timing{};
    uint8_t raw[512]{};
    char mfg[4]{},name[16]{};
    uint16_t product=0;
    uint8_t wx=0,hy=0;
    static unsigned read(const unsigned &v) {return __atomic_load_n(&v,__ATOMIC_ACQUIRE);}
    static void put(unsigned &v,unsigned n) {__atomic_store_n(&v,n,__ATOMIC_RELEASE);}
    static void inc(unsigned &v) {__atomic_fetch_add(&v,1u,__ATOMIC_RELAXED);}
public:
    Stage state() const {return Stage(read(stage));}
    bool visible() const {const auto s=state();return s==Publishing || s==Showing;}
    bool halted() const {const auto s=state();return s==Disconnected || s==Pinned;}
    bool mayUnmap() const {return state()==Absent || state()==Disconnected;}
    bool broken() const {return read(failed)!=0;}
    void reject() {put(failed,1);}
    // The worker calls publish only after RBR training and verified scanout.
    bool publish(unsigned generation,unsigned count,const ShengDpTiming &t,
                 const ShengDpStatusSnapshot &s,const uint8_t *bytes) {
        if (state()!=Absent || broken() || generation<3 || generation==UINT32_MAX ||
            (count!=4 && count!=2) || !bytes || !s.dpcd_ok || s.dpcd.max_lanes<count ||
            s.dpcd.max_link_rate_khz<162000 || (s.dpcd.downstream_present && s.sink_count!=1) ||
            s.edid_bytes<128 || s.edid_bytes>sizeof raw || s.edid_bytes%128 ||
            !nx_dp_mode::fits(t,count,162000) || !nx_dp_mode::advertised(s.edid,t) ||
            !((t.h_active==1920 && t.v_active==1080 && count==4) ||
              (t.h_active==1280 && t.v_active==720))) return false;
        bool known=false;
        for (const auto &c:nx_dp_mode::codes)
            if ((c.vic==4 || c.vic==16 || c.vic==19 || c.vic==31) &&
                nx_dp_mode::same(t,c.timing)) known=true;
        if (!known) return false;
        const uint8_t header[]={0,255,255,255,255,255,255,0};
        if (memcmp(bytes,header,8)) return false;
        for (unsigned i=0;i<s.edid_bytes;i+=128)
            if (!sheng_dp_edid_checksum_ok(bytes+i)) return false;
        length=s.edid_bytes;
        memcpy(raw,bytes,length);
        gen=generation; lanes=count; timing=t; timing.preferred=1;
        memcpy(mfg,s.edid.mfg,sizeof mfg);mfg[3]=0;
        memcpy(name,s.edid.name,sizeof name);name[15]=0;
        product=s.edid.product_id;wx=s.edid.width_cm;hy=s.edid.height_cm;
        put(stage,Publishing);
        return true;
    }
    bool mode(ShengDpTiming *out) const {
        if (!out || !visible()) return false;
        *out=timing;
        return true;
    }
    // getDotPitch need not hold the work loop gate. The non-identifying
    // dimensions are immutable even across a final detach.
    unsigned widthCm() const {return visible() ? wx : 0u;}
    // Identity and EDID are read only by the IOMFB gate that calls leave().
    unsigned edid(uint8_t *out,unsigned capacity) const {
        if (!out || !visible() || capacity<length) return 0;
        memcpy(out,raw,length);return length;
    }
    void identify(char *maker,uint16_t *id,uint8_t *w,uint8_t *h,char *label) const {
        if (!visible()) return;
        if (maker) memcpy(maker,mfg,sizeof mfg);
        if (id) *id=product;
        if (w) *w=wx;
        if (h) *h=hy;
        if (label) memcpy(label,name,sizeof name);
    }
    bool join(const ShengDpTiming &t) {
        unsigned expected=Publishing;
        return state()==Publishing && !broken() && nx_dp_mode::same(t,timing) &&
               __atomic_compare_exchange_n(&stage,&expected,Showing,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    }
    void heartbeat() {if (state()==Showing) inc(client);}
    // A zero ticket is a refusal. The display retains the descriptor
    // and its surface until the new slot has crossed a hardware vblank.
    unsigned offer(unsigned index,unsigned stride,unsigned w,unsigned h,uint64_t mappedBytes) {
        Frame f{index,stride};
        const auto n=read(seq);
        if (state()!=Showing || broken() || read(ack)!=n || n>=UINT32_MAX-1 ||
            w!=timing.h_active || h!=timing.v_active || !f.valid(w,h) ||
            mappedBytes>32u*1024*1024 || mappedBytes<uint64_t(stride)*h) {
            inc(rejects);return 0;
        }
        next=f;
        if (index==7) inc(blanks);
        put(seq,n+1);
        return n+1;
    }
    bool latched(unsigned ticket) const {return ticket && read(ack)==ticket;}
    unsigned pull(Frame &out) const {
        if (state()!=Showing || broken()) return 0;
        const auto n=read(seq);
        if (!n || read(ack)==n) return 0;
        out=next;
        return n;
    }
    bool retire(unsigned ticket) {
        if (state()!=Showing || !ticket || read(seq)!=ticket || read(ack)!=ticket-1) return false;
        if (next.index!=7) inc(images);
        put(ack,ticket);
        return true;
    }
    void vblank(unsigned delta) {__atomic_fetch_add(&frames,delta,__ATOMIC_RELAXED);}
    void checked() {inc(checks);}
    unsigned beats() const {return read(client);}
    void suspend() {
        if (visible()) put(stage,Quiescing);
    }
    void finish(bool safe) {
        if (state()==Quiescing) put(stage,safe ? Disconnected : Pinned);
    }
    // Called only on the producer's gate, after its last read of the EDID.
    void leave() {
        if (!halted() || read(offline)) return;
        memset(raw,0,sizeof raw);memset(mfg,0,sizeof mfg);memset(name,0,sizeof name);
        length=product=0;
        put(offline,1);
    }
    View view() const {
        const auto s=state();
        if (s==Absent) return {};
        return {unsigned(s),gen,timing.h_active,timing.v_active,timing.refresh_hz,lanes,
                read(seq),read(ack),read(blanks),read(rejects),read(frames),read(client),read(checks),read(images),
                read(offline)!=0};
    }
};
} // namespace nx_desk
