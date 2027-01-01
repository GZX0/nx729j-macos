// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J DPTX0 -> USB-C / HDMI hub. Use only advertised, progressive,
// uncompressed RGB timings that fit both the DPU and the actual DP link.
#pragma once
#include "ShengDpCore.h"
namespace nx_dp_mode {
// qcom,max-pclk-frequency-khz, DTBO 14, fragments 24 and 36.
constexpr uint32_t maxPixelClock = 675000;
constexpr bool lanes(unsigned n) { return n==1 || n==2 || n==4; }
constexpr bool rate(unsigned r) { return r==162000 || r==270000 || r==540000 || r==810000; }
inline bool caps(const uint8_t data[16], ShengDpDpcdCaps &out) {
    out={};
    if (!data || data[0]<0x10 || data[0]>0x21 || !lanes(data[2]&31u) ||
        (data[1]!=6 && data[1]!=10 && data[1]!=20 && data[1]!=30)) return false;
    return sheng_dp_dpcd_parse(data,&out)!=0;
}

// DPTX0 is used for a single SST stream. Do not select an MST path or
// infer which downstream socket is attached. Linux v6.18.66
// drm_dp_read_dpcd_caps / drm_dp_downstream_max_tmds_clock.
struct Receiver {
    uint8_t base[16]{},extended[16]{},ports[60]{};
    uint8_t count=0; // DP_GET_SINK_COUNT, excluding the CP_READY bit
    ShengDpDpcdCaps link{};
    const uint8_t *effective() const {
        return (base[14]&0x80) && extended[0]>=base[0] ? extended : base;
    }
    bool same(const Receiver &r) const {
        return count==r.count && !memcmp(base,r.base,sizeof base) &&
               !memcmp(extended,r.extended,sizeof extended) && !memcmp(ports,r.ports,sizeof ports);
    }
    static bool revision(unsigned rev) {
        return (rev>=0x10 && rev<=0x14) || rev==0x20 || rev==0x21;
    }
    template<class Read> bool observe(Read read) {
        *this={};
        if (!read(0,base,15) || !revision(base[0])) return false;
        if ((base[14]&0x80) && (!read(0x2200,extended,15) || !revision(extended[0]))) return false;
        const auto *cap=effective();
        if (!caps(cap,link) || (cap[14]&127)>4 || (cap[0]>=0x20 && !(cap[6]&1))) return false;
        if (!link.downstream_present) return true;
        uint8_t status=0;
        if (!read(0x200,&status,1)) return false;
        count=uint8_t((status&63u)|((status&128u)>>1));
        if (count!=1) return false;
        if (cap[0]==0x10) return true;
        const unsigned bytes=(cap[7]&15u)*((cap[5]&16) ? 4u : 1u);
        for (unsigned pos=0;pos<bytes;pos+=16) {
            const unsigned n=bytes-pos;
            if (!read(0x80+pos,ports+pos,n<16?n:16)) return false;
        }
        return true;
    }

    // Intersect all possible port limits when there is more than one
    // output and only one downstream sink. No converter programming.
    bool constrain(const uint8_t *edid,unsigned &lo,unsigned &hi) const {
        if (!link.downstream_present) return true;
        if (count!=1 || !edid) return false;
        const auto *cap=effective();
        const unsigned n=cap[7]&15u;
        const bool detail=(cap[5]&16)!=0;
        const bool dpInput=edid[19]==4 && (edid[20]&0x8f)==0x85;
        if (!n || cap[0]==0x10) {
            switch (cap[5]&6) {
                case 0: return true;
                case 4: lo=25000; if (hi>165000) hi=165000; return true;
                default: return false;
            }
        }
        for (unsigned i=0;i<n;++i) {
            const auto *info=ports+(detail?4:1)*i;
            const unsigned kind=info[0]&7;
            if (!kind || (kind==5 && dpInput)) continue;
            if (kind!=2 && kind!=3 && kind!=5) return false;
            lo=25000;
            unsigned limit=kind==2 ? 165000 : 300000;
            if (detail) {
                if (!info[1]) return false;
                limit=info[1]*2500u;
            }
            if (limit<hi) hi=limit;
        }
        return hi>=lo;
    }
};

// Progressive CTA-861 VICs with representable wide-bus timings.
// Numeric timings checked against Linux 6.18.66 drm_edid.c,
// edid_cea_modes_1. A second VIC can share identical signal timings.
struct VideoCode { uint8_t vic, alternate; ShengDpTiming timing; };
constexpr VideoCode codes[] = {
    {  2,  3, {27000,720,138,16,62,480,45,9,6,60,1,1,0}},
    {  4, 69, {74250,1280,370,110,40,720,30,5,5,60,0,0,0}},
    { 16, 76, {148500,1920,280,88,44,1080,45,4,5,60,0,0,0}},
    { 17, 18, {27000,720,144,12,64,576,49,5,5,50,1,1,0}},
    { 19, 68, {74250,1280,700,440,40,720,30,5,5,50,0,0,0}},
    { 29, 30, {54000,1440,288,24,128,576,49,5,5,50,1,1,0}},
    { 31, 75, {148500,1920,720,528,44,1080,45,4,5,50,0,0,0}},
    { 32, 72, {74250,1920,830,638,44,1080,45,4,5,24,0,0,0}},
    { 33, 73, {74250,1920,720,528,44,1080,45,4,5,25,0,0,0}},
    { 34, 74, {74250,1920,280,88,44,1080,45,4,5,30,0,0,0}},
    { 41, 70, {148500,1280,700,440,40,720,30,5,5,100,0,0,0}},
    { 42, 43, {54000,720,144,12,64,576,49,5,5,100,1,1,0}},
    { 47, 71, {148500,1280,370,110,40,720,30,5,5,120,0,0,0}},
    { 48, 49, {54000,720,138,16,62,480,45,9,6,120,1,1,0}},
    { 60, 65, {59400,1280,2020,1760,40,720,30,5,5,24,0,0,0}},
    { 61, 66, {74250,1280,2680,2420,40,720,30,5,5,25,0,0,0}},
    { 62, 67, {74250,1280,2020,1760,40,720,30,5,5,30,0,0,0}},
    { 63, 78, {297000,1920,280,88,44,1080,45,4,5,120,0,0,0}},
    { 64, 77, {297000,1920,720,528,44,1080,45,4,5,100,0,0,0}},
    { 79,  0, {59400,1680,1620,1360,40,720,30,5,5,24,0,0,0}},
    { 80,  0, {59400,1680,1488,1228,40,720,30,5,5,25,0,0,0}},
    { 81,  0, {59400,1680,960,700,40,720,30,5,5,30,0,0,0}},
    { 82,  0, {82500,1680,520,260,40,720,30,5,5,50,0,0,0}},
    { 83,  0, {99000,1680,520,260,40,720,30,5,5,60,0,0,0}},
    { 84,  0, {165000,1680,320,60,40,720,105,5,5,100,0,0,0}},
    { 85,  0, {198000,1680,320,60,40,720,105,5,5,120,0,0,0}},
    { 86,  0, {99000,2560,1190,998,44,1080,20,4,5,24,0,0,0}},
    { 87,  0, {90000,2560,640,448,44,1080,45,4,5,25,0,0,0}},
    { 88,  0, {118800,2560,960,768,44,1080,45,4,5,30,0,0,0}},
    { 90,  0, {198000,2560,440,248,44,1080,20,4,5,60,0,0,0}},
    { 91,  0, {371250,2560,410,218,44,1080,170,4,5,100,0,0,0}},
    { 92,  0, {495000,2560,740,548,44,1080,170,4,5,120,0,0,0}},
    { 93,103, {297000,3840,1660,1276,88,2160,90,8,10,24,0,0,0}},
    { 94,104, {297000,3840,1440,1056,88,2160,90,8,10,25,0,0,0}},
    { 95,105, {297000,3840,560,176,88,2160,90,8,10,30,0,0,0}},
    { 96,106, {594000,3840,1440,1056,88,2160,90,8,10,50,0,0,0}},
    { 97,107, {594000,3840,560,176,88,2160,90,8,10,60,0,0,0}},
    {108,109, {90000,1280,1220,960,40,720,30,5,5,48,0,0,0}},
    {110,  0, {99000,1680,1070,810,40,720,30,5,5,48,0,0,0}},
    {111,112, {148500,1920,830,638,44,1080,45,4,5,48,0,0,0}},
    {113,  0, {198000,2560,1190,998,44,1080,20,4,5,48,0,0,0}},
    {114,116, {594000,3840,1660,1276,88,2160,90,8,10,48,0,0,0}},
};
inline bool programmable(const ShengDpTiming &m) {
    if (!m.pixel_clock_khz || m.pixel_clock_khz>maxPixelClock ||
        m.h_active<320 || m.v_active<240 || m.h_active>3840 || m.v_active>2160 ||
        ((m.pixel_clock_khz|m.h_active|m.h_sync_width|m.h_blank)&1u) ||
        !m.h_sync_width || !m.v_sync_width || !m.h_front_porch || !m.v_front_porch ||
        m.h_front_porch+m.h_sync_width>=m.h_blank || m.v_front_porch+m.v_sync_width>=m.v_blank ||
        m.refresh_hz<24 || m.refresh_hz>165) return false;
    ShengDpDpuPlan plan{};
    return sheng_dp_dpu_plan_mode(&m,&plan)!=0;
}

// HDMI over a DP converter carries RGB8 in this driver. A legacy HDMI
// sink with no TMDS declaration is limited to the single-link baseline.
// A Forum declaration above 340 MHz also needs SCDC. No FRL/DSC/Y420.
struct Downstream {
    bool hdmi=false, legacy=false, forum=false, scdc=false;
    uint32_t legacyKHz=0, forumKHz=0;
    uint32_t limit() const {
        if (!hdmi) return maxPixelClock;
        const uint32_t old=legacyKHz ? (legacyKHz>340000 ? 340000 : legacyKHz) : 165000;
        if (!forumKHz) return old;
        if (forumKHz<=340000) return legacyKHz && old<forumKHz ? old : forumKHz;
        return scdc ? (forumKHz>600000 ? 600000 : forumKHz) : old;
    }
    bool block(const uint8_t *x,unsigned number) {
        if (!sheng_dp_edid_checksum_ok(x) || !x[0]) return false;
        if (x[0]!=2) return true;
        if (x[1]<1 || x[1]>4 || x[2]>127 || (x[2] && x[2]<4)) return false;
        if (x[1]<3) return x[2]==0 || x[2]==4; // no revision-3 data blocks
        const unsigned end=x[2];
        for (unsigned p=4;p<end;) {
            const auto *d=x+p;
            const unsigned tag=d[0]>>5,n=d[0]&31;
            if (p+1+n>end || (tag==7 && !n) || (tag==3 && n<3)) return false;
            const bool vsdb=tag==3 && d[1]==3 && d[2]==12 && d[3]==0;
            const bool hf=tag==3 && d[1]==0xd8 && d[2]==0x5d && d[3]==0xc4;
            if (vsdb) {
                if (n<5) return false;
                const uint32_t k=n>=7 ? d[7]*5000u : 0;
                if (legacy && k!=legacyKHz) return false;
                hdmi=legacy=true;
                legacyKHz=k;
            } else if (hf || (tag==7 && d[1]==0x79)) {
                if (n<7) return false;
                const uint32_t k=d[5]*5000u;
                const bool hasScdc=(d[6]&0x80)!=0;
                if (forum && (k!=forumKHz || hasScdc!=scdc)) return false;
                hdmi=forum=true;
                scdc=hasScdc;
                forumKHz=k;
            } else if (tag==7 && d[1]==0x78) {
                // HDMI Forum extension count override is the very first
                // block in the very first CTA extension or it is invalid.
                if (number!=1 || p!=4 || n!=2 || !d[2]) return false;
            }
            p+=1+n;
        }
        return true;
    }
};
inline unsigned extensions(const uint8_t *base,const uint8_t *first) {
    if (!base || !base[126]) return 0;
    if (first && first[0]==2 && first[1]>=3 && first[2]>=7 && first[2]<=127 &&
        first[4]==0xe2 && first[5]==0x78 && first[6] && sheng_dp_edid_checksum_ok(first))
        return first[6];
    return base[126];
}

inline bool same(const ShengDpTiming &a,const ShengDpTiming &b);

// Do not let an unsupported DTD mask a lower-bandwidth CTA timing with
// the same rounded resolution/refresh. Keep the best fitting mode for
// each possible trained link even if the TV advertises >16 modes.
inline void add(ShengDpEdidInfo &edid,const ShengDpTiming &m,unsigned cap) {
    if (m.pixel_clock_khz>cap || !programmable(m) || edid.mode_count>SHENG_DP_MAX_MODES) return;
    for (unsigned i=0;i<edid.mode_count;++i) {
        if (same(edid.modes[i],m)) {
            if (m.preferred) edid.modes[i].preferred=1;
            return;
        }
    }
    if (edid.mode_count<SHENG_DP_MAX_MODES) {
        edid.modes[edid.mode_count++]=m;
        return;
    }
    constexpr unsigned last=SHENG_DP_MAX_MODES;
    static_assert(last>=13,"one fallback plus up to twelve trained-link choices");
    auto at=[&](unsigned i)->const ShengDpTiming & { return i==last?m:edid.modes[i]; };
    auto score=[](const ShengDpTiming &t) {
        return (uint64_t(t.preferred!=0)<<48)+uint64_t(t.h_active)*t.v_active*t.refresh_hz;
    };
    unsigned low=0;
    for (unsigned i=1;i<=last;++i)
        if (at(i).pixel_clock_khz<at(low).pixel_clock_khz) low=i;
    bool keep[last+1]{};
    keep[low]=true;
    constexpr unsigned rates[]={162000,270000,540000,810000};
    for (unsigned n=1;n<=4;n*=2) for (auto r:rates) {
        const unsigned limit=sheng_dp_max_pclk_for_link(r,uint8_t(n));
        unsigned best=low;
        for (unsigned i=0;i<=last;++i)
            if (at(i).pixel_clock_khz<=limit && score(at(i))>score(at(best))) best=i;
        keep[best]=true;
    }
    unsigned victim=last;
    for (unsigned i=0;i<last;++i)
        if (!keep[i] && (keep[victim] || score(at(i))<score(at(victim)))) victim=i;
    if (victim!=last) edid.modes[victim]=m;
}

inline void video(ShengDpEdidInfo &edid, unsigned svd,unsigned cap=maxPixelClock) {
    // CTA non-native VIC 193 and higher must not become native VIC 65+.
    const bool native=svd>=129 && svd<=192;
    const unsigned vic=native ? (svd&127u) : svd;
    if (!vic) return;
    for (const auto &item:codes) {
        if (item.vic!=vic && item.alternate!=vic) continue;
        auto m=item.timing;
        m.preferred=native;
        add(edid,m,cap);
        break;
    }
}
inline void detailed(ShengDpEdidInfo &edid,const uint8_t *d,bool preferred,unsigned cap) {
    // Progressive digital separate-sync only. Stereo layouts cannot be
    // sent by the current DPTX path.
    if ((d[17]&0xf8)!=0x18 || (d[17]&1)) return;
    ShengDpEdidInfo one{};
    sheng_dp_edid_parse_dtd(&one,d,preferred);
    if (one.mode_count) add(edid,one.modes[0],cap);
}
inline bool parse(const uint8_t *raw, unsigned len, ShengDpEdidInfo &out,const Receiver *peer=nullptr) {
    out={};
    if (!raw || len<128 || len>512 || len%128 || raw[18]!=1 || raw[19]>4 ||
        len/128!=1u+extensions(raw,len>128?raw+128:nullptr)) return false;
    Downstream sink{};
    if (raw[19]==4 && (raw[20]&0x80) && ((raw[20]&15)==2 || (raw[20]&15)==3)) sink.hdmi=true;
    // Validate the entire collection before importing DTDs *or* audio
    // flags. A corrupt extension must not leave a valid partial snapshot.
    for (unsigned blk=128;blk<len;blk+=128)
        if (!sink.block(raw+blk,blk/128)) return false;
    unsigned cap=sink.limit(),floorKHz=0;
    if (peer && !peer->constrain(raw,floorKHz,cap)) return false;
    if (!sheng_dp_edid_parse_modes(raw,len,&out,0)) return false;
    out.mode_count=0;
    memset(out.modes,0,sizeof(out.modes));
    for (unsigned p=54;p<126;p+=18)
        detailed(out,raw+p,p==54 && (raw[19]>=4 || (raw[24]&2)),cap);
    for (unsigned blk=128;blk<len;blk+=128) {
        const auto *x=raw+blk;
        if (x[0]!=2 || !x[2]) continue;
        const unsigned end=x[2];
        for (unsigned p=end,i=0;p+18<=127;p+=18,++i) {
            if (!(x[p] || x[p+1])) break;
            detailed(out,x+p,i<(x[3]&15u),cap);
        }
        if (x[1]<3) continue;
        for (unsigned p=4;p<end;) {
            const unsigned tag=x[p]>>5, size=x[p]&31u;
            ++p;
            if (tag==2) for (unsigned j=0;j<size;++j) video(out,x[p+j],cap);
            p+=size;
        }
    }
    if (floorKHz) {
        unsigned keep=0;
        for (unsigned i=0;i<out.mode_count;++i)
            if (out.modes[i].pixel_clock_khz>=floorKHz) out.modes[keep++]=out.modes[i];
        while (out.mode_count>keep) out.modes[--out.mode_count]={};
    }
    if (out.mode_count) return true;
    out={};
    return false;
}

// The first extension can expand or reduce the base count (HF-EEODB).
// Do not hand a short, unverified prefix to mode selection or IOKit.
template<class Read>
unsigned readEdid(uint8_t (&raw)[512],ShengDpEdidInfo &out,Read read,const Receiver *peer=nullptr) {
    out={};
    memset(raw,0,sizeof(raw));
    unsigned count=0;
    for (unsigned b=0;b<4;++b) {
        uint8_t *dst=raw+128*b;
        if (!read(b,dst) || !sheng_dp_edid_checksum_ok(dst)) break;
        if (!b) count=extensions(raw,nullptr);
        if (b==1) count=extensions(raw,dst);
        if (b==count) {
            const unsigned length=(b+1)*128;
            if (parse(raw,length,out,peer)) return length;
            break;
        }
        if (b && count>3) break;
    }
    memset(raw,0,sizeof(raw));
    return 0;
}
// Writers flag hotplug/suspend before taking the worker's lock. Only
// clear a writer's flag after updating the state under that same lock.
struct Pending {
    uint32_t changes;
    void announce() { __atomic_fetch_add(&changes,1u,__ATOMIC_ACQ_REL); }
    void applied() { __atomic_fetch_sub(&changes,1u,__ATOMIC_RELEASE); }
    bool quiet() const { return !__atomic_load_n(&changes,__ATOMIC_ACQUIRE); }
};

// On a deferred I2C-over-AUX transaction the adaptor can lose its offset
// and E-DDC segment. Re-issue both selectors before retrying a 16-byte
// read. Do not retry a NACK, transport fault or short response.
template<class Transfer,class Current,class Delay>
bool eddc(unsigned block,uint8_t *dst,Transfer xfer,Current current,Delay delay) {
    if (!dst || block>=4) return false;
    memset(dst,0,128);
    uint8_t tmp[128]{};
    unsigned defers=0;
    for (unsigned off=0;off<128;off+=16) {
        for (;;) {
            if (!current()) return false;
            uint8_t segment=uint8_t(block/2),address=uint8_t((block&1)*128+off);
            int rc=1;
            if (segment) rc=xfer(false,0x30,&segment,1,true);
            if (!current()) return false;
            if (rc==1) rc=xfer(false,0x50,&address,1,true);
            if (!current()) return false;
            if (rc==1) {
                rc=xfer(true,0x50,tmp+off,16,false);
                if (!current()) return false;
                if (rc==16) break;
            }
            if (rc!=-2 || ++defers>7) return false;
            delay();
        }
    }
    if (!current() || !sheng_dp_edid_checksum_ok(tmp)) return false;
    memcpy(dst,tmp,sizeof tmp);
    return true;
}

// Build one discovery result. Keep raw bytes private until the remote
// capabilities, descriptors and EDID agree across both observations.
template<class Dpcd,class Edid,class Current>
bool discover(ShengDpStatusSnapshot &s,uint8_t (&dpcd)[16],uint8_t (&raw)[512],
              Dpcd readCaps,Edid readBlock,Current current) {
    auto withdraw=[&]() {
        s.dpcd_ok=s.sink_count=0;
        s.edid_bytes=0;
        s.dpcd={};
        s.edid={};
        memset(raw,0,sizeof raw);
        memset(dpcd,0,sizeof dpcd);
        return false;
    };
    withdraw();
    Receiver first{},last{};
    auto cap=[&](unsigned addr,uint8_t *data,unsigned n) {
        return n && n<=16 && current() && readCaps(addr,data,uint8_t(n)) && current();
    };
    auto block=[&](unsigned index,uint8_t *data) {
        return current() && readBlock(index,data) && current();
    };
    if (!first.observe(cap)) return false;
    const unsigned n=readEdid(raw,s.edid,block,&first);
    if (!n) return withdraw();
    uint8_t verify[128]{};
    for (unsigned i=0;i<n/128;++i) {
        memset(verify,0,sizeof verify);
        if (!block(i,verify) || memcmp(verify,raw+i*128,sizeof verify)) return withdraw();
    }
    if (!last.observe(cap) || !first.same(last) || !current()) return withdraw();
    memcpy(dpcd,first.effective(),sizeof dpcd);
    s.dpcd=first.link;
    s.sink_count=first.count;
    s.dpcd_ok=1;
    s.edid_bytes=n;
    return true;
}

inline bool fits(const ShengDpTiming &m,unsigned count,unsigned khz) {
    return lanes(count) && rate(khz) && programmable(m) &&
           m.pixel_clock_khz<=sheng_dp_max_pclk_for_link(khz,uint8_t(count));
}
inline bool same(const ShengDpTiming &a,const ShengDpTiming &b) {
    return a.pixel_clock_khz==b.pixel_clock_khz && a.h_active==b.h_active &&
           a.h_blank==b.h_blank && a.h_front_porch==b.h_front_porch &&
           a.h_sync_width==b.h_sync_width && a.v_active==b.v_active &&
           a.v_blank==b.v_blank && a.v_front_porch==b.v_front_porch &&
           a.v_sync_width==b.v_sync_width && a.refresh_hz==b.refresh_hz &&
           a.h_sync_neg==b.h_sync_neg && a.v_sync_neg==b.v_sync_neg;
}
inline bool advertised(const ShengDpEdidInfo &edid,const ShengDpTiming &mode) {
    if (!edid.valid || edid.mode_count>SHENG_DP_MAX_MODES) return false;
    for (unsigned i=0;i<edid.mode_count;++i) if (same(edid.modes[i],mode)) return true;
    return false;
}
// Constrain DPTX0 to the lowest validated SM8550 profile for each
// progressive RGB888 timing. Pin D leaves the second pair with USB.
inline unsigned streamRate(const ShengDpTiming &mode,unsigned count) {
    if (count!=2 && count!=4) return 0;
    for (const auto &entry:codes) {
        if ((entry.vic==16 || entry.vic==31 || entry.vic==4 || entry.vic==19) &&
            same(mode,entry.timing)) {
            const unsigned khz=(count==2 && mode.pixel_clock_khz==148500)?270000u:162000u;
            return fits(mode,count,khz)?khz:0u;
        }
    }
    return 0;
}
// The external display gets the link actually trained, not the sink's
// theoretical maximum. The owner must pin and translate the surface.
inline uint32_t trainedClock(const ShengDpStatusSnapshot &s) {
    if (!s.trained || !s.cr_ok || !s.eq_ok || !s.dp_active || !s.alt_valid ||
        !s.hpd_state || !s.dpcd_ok || !s.edid.valid || !s.edid.mode_count ||
        s.edid.mode_count>SHENG_DP_MAX_MODES || (s.dpcd.downstream_present && s.sink_count!=1) ||
        !lanes(s.link_lanes) || !rate(s.link_rate_khz) ||
        !lanes(s.dpcd.max_lanes) || !rate(s.dpcd.max_link_rate_khz) ||
        s.link_lanes>s.dpcd.max_lanes || s.link_lanes>(s.four_lane?4u:2u) ||
        s.link_rate_khz>s.dpcd.max_link_rate_khz) return 0;
    const auto usable=sheng_dp_max_pclk_for_link(s.link_rate_khz,s.link_lanes);
    return usable<maxPixelClock?usable:maxPixelClock;
}
inline bool usable(const ShengDpStatusSnapshot &s,const ShengDpTiming &mode) {
    return mode.pixel_clock_khz<=trainedClock(s) && programmable(mode) && advertised(s.edid,mode);
}
// ShengUfs d9cdb02 SmmuTakeover.h. Of its 16 x 64 MiB windows only
// 4..7 belong to the external display. Limit each fetch to 32 MiB.
constexpr uint32_t window(unsigned slot) {
    return slot>=4 && slot<=7 ? 0x10000000u+(slot<<26) : 0;
}
inline bool frame(uint32_t w,uint32_t h,uint32_t iova,uint32_t stride) {
    if (w<320 || h<240 || w>3840 || h>2160 || (w&1) || stride<w*4u || stride>0xffff ||
        (stride&3) || (iova&0x3ffffffu) || iova<window(4) || iova>window(7)) return false;
    const uint64_t span=uint64_t(stride)*h;
    return span<=32u*1024u*1024u && uint64_t(iova)+span<=(1ull<<32);
}
inline unsigned publish(const ShengDpStatusSnapshot &s,ShengDpTiming *out,unsigned capacity) {
    if (!out || !capacity || !s.active_mode_valid || !usable(s,s.active_mode)) return 0;
    // Give the compositor an unambiguous initial choice even when several
    // timings are tagged native or share a nominal resolution and rate.
    out[0]=s.active_mode;
    out[0].preferred=1;
    unsigned used=1;
    for (unsigned i=0;i<s.edid.mode_count && used<capacity;++i) {
        const auto &m=s.edid.modes[i];
        if (!same(m,s.active_mode) && fits(m,s.link_lanes,s.link_rate_khz)) {
            out[used]=m;
            out[used++].preferred=0;
        }
    }
    return used;
}

inline bool pick(const ShengDpEdidInfo &edid,unsigned count,unsigned khz,
                 ShengDpTiming &out,unsigned requested=SHENG_DP_MAX_MODES) {
    out={};
    if (!edid.valid || edid.mode_count>SHENG_DP_MAX_MODES) return false;
    uint64_t best=0;
    for (unsigned i=0;i<edid.mode_count;++i) {
        const auto &m=edid.modes[i];
        if (!fits(m,count,khz)) continue;
        if (i==requested) { out=m; return true; }
        const uint64_t score=(m.preferred ? uint64_t(1)<<48 : 0) +
            uint64_t(m.h_active)*m.v_active*m.refresh_hz;
        if (score>best) { best=score; out=m; }
    }
    return best!=0;
}

// Try only combinations with a usable advertised timing, never activate
// lanes reserved for USB3 or retry the tablet's reversed PCB wiring.
// A slower successful link may require a different mode.
template<class Train>
bool train(const ShengDpEdidInfo &edid,const ShengDpDpcdCaps &sink,bool four,
           unsigned preferred,Train attempt,ShengDpTiming &mode) {
    mode={};
    if (!lanes(sink.max_lanes) || !rate(sink.max_link_rate_khz)) return false;
    const unsigned maxLanes=four ? 4 : 2;
    constexpr unsigned rates[]={810000,540000,270000,162000};
    for (unsigned n=sink.max_lanes<maxLanes ? sink.max_lanes : maxLanes;n;n>>=1) {
        ShengDpTiming top{};
        if (!pick(edid,n,sink.max_link_rate_khz,top,preferred)) continue;
        const unsigned first=sheng_dp_choose_link_rate(&top,uint8_t(n),sink.max_link_rate_khz);
        if (attempt(first,uint8_t(n))) {mode=top;return true;}
        for (auto r:rates) {
            if (r>sink.max_link_rate_khz || r==first) continue;
            ShengDpTiming candidate{};
            if (!pick(edid,n,r,candidate,preferred)) continue;
            if (attempt(r,uint8_t(n))) {mode=candidate;return true;}
        }
    }
    return false;
}
} // namespace nx_dp_mode
