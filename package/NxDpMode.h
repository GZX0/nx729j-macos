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
        ((m.pixel_clock_khz|m.h_active|m.h_sync_width|m.h_blank)&1u) ||
        !m.h_sync_width || !m.v_sync_width || !m.h_front_porch || !m.v_front_porch ||
        m.h_front_porch+m.h_sync_width>=m.h_blank || m.v_front_porch+m.v_sync_width>=m.v_blank ||
        m.refresh_hz<24 || m.refresh_hz>165) return false;
    ShengDpDpuPlan plan{};
    return sheng_dp_dpu_plan_mode(&m,&plan)!=0;
}

inline void video(ShengDpEdidInfo &edid, unsigned svd) {
    // CTA non-native VIC 193 and higher must not become native VIC 65+.
    const bool native=svd>=129 && svd<=192;
    const unsigned vic=native ? (svd&127u) : svd;
    if (!vic) return;
    for (const auto &item:codes) {
        if (item.vic!=vic && item.alternate!=vic) continue;
        auto m=item.timing;
        m.preferred=native;
        if (programmable(m)) sheng_dp_edid_add_mode(&edid,&m);
        break;
    }
}
inline bool parse(const uint8_t *raw, unsigned len, ShengDpEdidInfo &out) {
    out={};
    if (!raw || len<128 || len>512 || len%128 || len/128>1u+raw[126] ||
        !sheng_dp_edid_parse_modes(raw,len,&out,0)) return false;
    unsigned kept=0;
    for (unsigned i=0;i<out.mode_count;++i)
        if (programmable(out.modes[i])) out.modes[kept++]=out.modes[i];
    out.mode_count=uint8_t(kept);
    for (unsigned blk=128;blk<len;blk+=128) {
        const auto *x=raw+blk;
        if (x[0]!=2 || x[1]<3 || x[2]<4 || x[2]>127 || !sheng_dp_edid_checksum_ok(x)) continue;
        // Reject a broken data block collection as a unit. Never reinterpret
        // an extended (including YCbCr 4:2:0-only) video block as RGB modes.
        unsigned end=x[2],p=4;
        while (p<end) p+=1u+(x[p]&31u);
        if (p!=end) continue;
        for (p=4;p<end;) {
            const unsigned tag=x[p]>>5, size=x[p]&31u;
            ++p;
            if (tag==2) for (unsigned j=0;j<size;++j) video(out,x[p+j]);
            p+=size;
        }
    }
    return out.mode_count>0;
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
