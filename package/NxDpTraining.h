// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J: one SST receiver on a fresh Pin C or Pin D assignment. See
// Linux 6.18.66 drm_dp.h, drm_dp_helper.c and msm/dp/dp_ctrl.c.
// The discovery entrypoint cannot enter this state machine. No mode,
// drive strength, register or DPCD payload comes from a sysctl.
#pragma once
#include "NxDpAux.h"

namespace nx_dp_aux {
struct LinkResult {
    enum Stage : unsigned { Off, Timing, Standby, Source, Coding, Recovery, Equalization,
                            Disable, Stabilize, Show, Done };
    Stage stage=Off;
    unsigned khz=0, width=0, height=0, hz=0, pattern=0, lanes=0;
    unsigned swing=0, pre=0, cr=0, eq=0, state=0, sent=0;
    bool recovered=false, aligned=false, stable=false, receiverRestored=false, sourceRestored=false;
    bool pending=false;
};

inline bool chartMode(const ShengDpEdidInfo &edid,ShengDpTiming &m,unsigned lanes=4,
                      unsigned limit=162000) {
    if (lanes!=4 && lanes!=2) return false;
    // Known progressive CTA timings, in order. Never synthesize a
    // fallback when no matching timing survived both EDID reads.
    constexpr unsigned order[]={16,31,4,19};
    for (auto id:order) for (const auto &entry:nx_dp_mode::codes) {
        if (entry.vic!=id || !nx_dp_mode::advertised(edid,entry.timing)) continue;
        const unsigned khz=nx_dp_mode::streamRate(entry.timing,lanes);
        if (khz && khz<=limit) {m=entry.timing; return true;}
    }
    return false;
}
template<class IO,class Tx>
class Training {
    Transfer<IO> &auxiliary;
    Tx &tx;
    LinkResult &r;
    uint8_t before[9]{}, current[9]{};
    bool touched=false;
    bool sameSink() {return !auxiliary.result.error && auxiliary.io.attached();}
    bool read(unsigned address,uint8_t *data,unsigned count) {
        if (!((address==0x100 && count==9) || (address==0x202 && count==6) ||
              ((address==0x600 || address==0x111) && count==1))) return false;
        return sameSink() && auxiliary.packet(true,true,address,data,count,false)==int(count);
    }
    static bool level(uint8_t b) {
        return !(b&0xc0) && (b&3u)+((b>>3)&3u)<=3;
    }
    static bool known(const uint8_t *p) {
        // An idle receiver may retain a prior standard 8b/10b tuple.
        // Refuse eDP rate tables, custom patterns and reserved bits.
        if (p[0] && p[0]!=6 && p[0]!=10 && p[0]!=20 && p[0]!=30) return false;
        if (p[1] && ((p[1]&0x60) || !nx_dp_mode::lanes(p[1]&31))) return false;
        if (p[2] || (p[7]&~16u) || p[8]>1) return false;
        for (unsigned i=3;i<7;++i) if (!level(p[i])) return false;
        return true;
    }
    uint8_t rateCode() const {
        if (r.khz==162000) return 6;
        return r.khz==270000 && r.lanes==2 && r.width==1920 && r.height==1080 &&
               (r.hz==50 || r.hz==60) ? 10:0;
    }
    bool write(unsigned index,uint8_t *p,unsigned n,bool returning=false) {
        // Permit only complete groups. A saved value may be written
        // back only to its original address on this same insertion.
        if (!p || !((index==0 && n==2) || (index==2 && n==1) ||
                    (index==3 && n==r.lanes) || (index==7 && n==2))) return false;
        if (returning) {
            if (memcmp(p,before+index,n) || !known(before)) return false;
        } else if (!index) {
            if (!p[0] || p[0]!=rateCode() || (p[1]&127)!=r.lanes) return false;
        } else if (index==2) {
            if (*p!=0 && *p!=0x21 && *p!=0x22 && *p!=0x23 && *p!=7) return false;
        } else if (index==3) {
            if (!level(p[0])) return false;
            for (unsigned i=1;i<n;++i) if (p[0]!=p[i]) return false;
        } else if (p[0] || p[1]!=1) return false;
        if (!sameSink()) return false;
        r.pending=touched=true;
        if (auxiliary.packet(true,false,0x100+index,p,n,false)!=int(n)) return false;
        ++r.sent;
        memcpy(current+index,p,n);
        return true;
    }
    bool unchanged() {
        uint8_t observed[9]{};
        return read(0x100,observed,9) && !memcmp(current,observed,9);
    }
    bool save(const ShengDpDpcdCaps &cap) {
        uint8_t v=0;
        if (cap.rev>=0x11 && (!read(0x600,&v,1) || v!=1)) return false;
        if (cap.rev>=0x12 && (!read(0x111,&v,1) || v)) return false;
        if (!read(0x100,before,9) || !known(before)) return false;
        memcpy(current,before,9);
        return unchanged();
    }
    bool restore() {
        if (!touched) return true;
        if (!unchanged()) return false;
        if (current[2] && !write(2,before+2,1,true)) return false;
        if (memcmp(current+3,before+3,r.lanes) && !write(3,before+3,r.lanes,true)) return false;
        if (memcmp(current+7,before+7,2) && !write(7,before+7,2,true)) return false;
        if (memcmp(current,before,2) && !write(0,before,2,true)) return false;
        return unchanged() && !memcmp(current,before,9);
    }
    bool drive(uint8_t v,uint8_t p) {
        if (v>3 || p>3 || v+p>3 || !sameSink() || !tx.levels(v,p)) return false;
        const uint8_t b=uint8_t(v|(p<<3)|(v==3?4:0)|(p==3?32:0));
        uint8_t setting[4]={b,b,b,b};
        if (!write(3,setting,r.lanes)) return false;
        r.swing=v; r.pre=p;
        return true;
    }
    bool pattern(unsigned which) {
        uint8_t b=which==4 ? 7 : which ? uint8_t(32+which) : 0;
        if (which && (!sameSink() || !tx.pattern(which))) return false;
        if (!write(2,&b,1)) return false;
        if (!which && (!sameSink() || !tx.pattern(0))) return false;
        return true;
    }
    bool sample(unsigned us,uint8_t (&st)[6]) {
        if (!sameSink()) return false;
        auxiliary.io.delayUs(us);
        if (!read(0x202,st,6)) return false;
        r.state=st[0]|(unsigned(st[1])<<8)|(unsigned(st[2])<<16);
        // Inter-lane status in bit 0. A converter changing its
        // downstream connection invalidates the entire observation.
        return !(st[2]&0x40) && sameSink();
    }
    bool synchronize(const ShengDpDpcdCaps &cap,unsigned interval) {
        r.stage=LinkResult::Coding;
        uint8_t link[2]={rateCode(),uint8_t(r.lanes|(cap.enhanced_frame?128:0))}, coding[2]={0,1};
        if (!unchanged() || !write(0,link,2) || !write(7,coding,2) || !unchanged()) return false;
        const unsigned crUs=cap.rev>=0x14 || !interval ? 100 : interval*4000;
        const unsigned eqUs=interval ? interval*4000 : 400;
        uint8_t st[6]{},v=0,p=0;
        r.stage=LinkResult::Recovery;
        if (!pattern(1) || !drive(0,0)) return false;
        unsigned repeated=0;
        for (unsigned i=0;i<10;++i) {
            ++r.cr;
            if (!sample(crUs,st)) return false;
            if (sheng_dp_check_cr(st,r.lanes)) {r.recovered=true;break;}
            if (v==3 || i==9) return false;
            const uint8_t previous=v;
            sheng_dp_adjust_levels(st,r.lanes,&v,&p);
            repeated=v==previous ? repeated+1 : 0;
            if (repeated>=4 || !drive(v,p)) return false;
        }
        r.stage=LinkResult::Equalization;
        r.pattern=cap.rev>=0x14 && cap.tps4_supported ? 4 :
                  cap.rev>=0x12 && cap.tps3_supported ? 3 : 2;
        if (!r.recovered || !pattern(r.pattern)) return false;
        for (unsigned i=0;i<6;++i) {
            ++r.eq;
            if (!sample(eqUs,st) || !sheng_dp_check_cr(st,r.lanes)) return false;
            if (sheng_dp_check_eq(st,r.lanes)) {r.aligned=true; break;}
            sheng_dp_adjust_levels(st,r.lanes,&v,&p);
            if (i==5 || !drive(v,p)) return false;
        }
        r.stage=LinkResult::Disable;
        if (!r.aligned || !pattern(0)) return false;
        r.stage=LinkResult::Stabilize;
        r.stable=sample(eqUs,st) && sheng_dp_check_eq(st,r.lanes) && unchanged();
        return r.stable;
    }
public:
    Training(Transfer<IO> &t,Tx &source,LinkResult &status):auxiliary(t),tx(source),r(status) {}
    template<class Show>
    bool run(const ShengDpStatusSnapshot &s,const uint8_t *caps,Show show,bool chart=false,unsigned count=4) {
        if (r.stage!=LinkResult::Off || touched) return false;
        r.stage=LinkResult::Timing;
        ShengDpTiming mode{};
        if (!caps || !s.dpcd_ok || !s.edid_bytes || (caps[14]&127)>4 || (caps[13]&1) ||
            (count!=2 && count!=4) || (s.dpcd.max_lanes!=2 && s.dpcd.max_lanes!=4) ||
            s.dpcd.max_lanes<count || !nx_dp_mode::rate(s.dpcd.max_link_rate_khz) || !sameSink()) return false;
        // On a split cable even a link-only trial exercises the same
        // profile as the subsequent scan. Generic probes stay at RBR.
        const bool video=(chart || count==2) && chartMode(s.edid,mode,count,s.dpcd.max_link_rate_khz);
        if (!video && (chart || !nx_dp_mode::pick(s.edid,count,162000,mode))) return false;
        r.lanes=count;
        r.khz=video?nx_dp_mode::streamRate(mode,count):162000;
        if (!r.khz || r.khz>s.dpcd.max_link_rate_khz) return false;
        r.width=mode.h_active; r.height=mode.v_active; r.hz=mode.refresh_hz;
        r.stage=LinkResult::Standby;
        if (auxiliary.result.frames>188 || !save(s.dpcd)) return false;
        r.stage=LinkResult::Source;
        bool ok=sameSink() && tx.start(s.dpcd.enhanced_frame!=0) &&
                synchronize(s.dpcd,caps[14]&127);
        if (ok) {
            r.stage=LinkResult::Show;
            ok=sameSink() && show(mode) && sameSink();
            if (ok && chart) {
                uint8_t st[6]{};
                ok=sample(400,st) && sheng_dp_check_eq(st,r.lanes);
                r.stable=ok;
            }
        }
        r.receiverRestored=restore();
        r.pending=!r.receiverRestored;
        // Local quiesce never depends on a peer acknowledging a write.
        r.sourceRestored=tx.stop();
        if (!ok || !r.receiverRestored || !r.sourceRestored || !sameSink()) return false;
        r.stage=LinkResult::Done;
        return true;
    }
};
} // namespace nx_dp_aux
