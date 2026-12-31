// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only NX729J RPMh inventory and SM8550 interconnect calculation.
// No RSC/register access or active/sleep/wake votes. Data is a copy of
// cmd-db shared with the ADSP survey, never a grant on a regulator.
#pragma once
#include "NxWcnRails.h"
namespace nx_io {
enum Link : unsigned {SN2,SN0,SH1,SH0,MC0,ACV,CN0,Count};
constexpr const char *links[Count]={"SN2","SN0","SH1","SH0","MC0","ACV","CN0"};
constexpr const char *rails[]={"ldoe1","ldoe3","ldob15","ldob5","ldof3","ldob16"};
constexpr unsigned railCount=sizeof rails/sizeof *rails;
constexpr unsigned usbRails=(1u<<5)-1, dpRails=0x13, fanRail=1u<<5;
enum class Speed : unsigned {Off, High, Super};

struct Flow {
    // Aggregated *other clients* at each node, before BCM scaling.
    // Average is summed, concurrent peaks take the maximum.
    uint32_t average=0,peak=0;
    bool known=false;
};
struct Vote {uint16_t x=0,y=0;};
struct Traffic {
    Vote row[Count]{};
    bool valid=false;
};
// Hardware inventory only. Neither a good record nor a known alias
// permits a software vote on a rail shared with WCN, audio or storage.
enum class RailCheck : unsigned char {
    Ok, Missing, Table, Route, Duplicate, Alias, Short, Kind
};
// The first record that blocked L15B. Never keep pointers into the
// transient cmd-db copy or print an untrusted resource name verbatim.
struct RailPeer {
    unsigned offset=0;
    char name[7]{};
    bool cross=false;
    struct Aux {
        uint16_t bytes=0;
        char kind='-';
    } target{}, alias{};
    enum class Match : uint8_t { Unavailable, Opaque, Shared, Equal, Different };
    Match match=Match::Unavailable;
    void capture(const uint8_t *key,unsigned slave,uint32_t address) {
        *this={};
        offset=address&15u;
        cross=slave!=nx_wcn::Vrm || address>>16!=nx_wcn::Vrm;
        // Linux v6.18 clk-rpmh.c: sm8550_rpmh_clocks selects exactly
        // these seven clka names on the VRM slave. Require zero padding.
        const bool clock=key[0]=='c' && key[1]=='l' && key[2]=='k' && key[3]=='a' &&
                         ((key[4]>='1' && key[4]<='4') || (key[4]>='6' && key[4]<='8')) &&
                         !key[5] && !key[6] && !key[7];
        const bool regulator=(key[0]=='l' && key[1]=='d' && key[2]=='o') ||
                             (key[0]=='s' && key[1]=='m' && key[2]=='p') ||
                             (key[0]=='b' && key[1]=='o' && key[2]=='b');
        const bool rail=regulator && key[3]>='a' && key[3]<='z' && key[4]>='1' && key[4]<='9' &&
                        (!key[5] || (key[5]>='0' && key[5]<='9')) && !key[6] && !key[7];
        if (cross || (!clock && !rail)) return;
        for (unsigned i=0;i<6;++i) name[i]=char(key[i]);
    }
    // Only compare zero-offset peers in the same VRM directory. Search
    // the copy again because the peer may appear before ldob15. A failed
    // comparison never changes the original Alias rejection.
    void compare(const uint8_t *db,size_t bytes,const uint8_t *slave,const uint8_t *peer) {
        using nx_wcn::word;
        if (cross || offset) return;
        const unsigned start=144u+word(slave+2),count=word(slave+6),base=144u+word(slave+4);
        if (start>bytes || count>(bytes-start)/24 || base<start+count*24) return;
        const uint8_t *found=nullptr;
        for (unsigned i=0;i<count;++i) {
            const auto *e=db+start+24*i;
            constexpr char key[8]="ldob15";
            unsigned n=0;
            while (n<8 && e[n]==uint8_t(key[n])) ++n;
            if (n!=8) continue;
            if (found || word(e+16)!=word(peer+16) || word(e+18)!=word(peer+18)) return;
            found=e;
        }
        if (!found) return;
        const auto aux=[&](const uint8_t *e,Aux &out) -> const uint8_t * {
            const unsigned at=base+word(e+22);
            out.bytes=word(e+20);
            if (at>bytes || out.bytes>bytes-at) return nullptr;
            if (out.bytes>=4) out.kind="0123456789abcdef"[db[at]&15u];
            return db+at;
        };
        const auto *a=aux(found,target),*b=aux(peer,alias);
        if (!a || !b) return;
        match=Match::Opaque;
        if (target.bytes<4 || alias.bytes<4) return;
        if (target.bytes!=alias.bytes) {match=Match::Different;return;}
        if (a==b) {match=Match::Shared;return;}
        if (target.bytes>8) return;
        match=Match::Equal;
        for (unsigned i=0;i<target.bytes;++i) if (a[i]!=b[i]) {match=Match::Different;break;}
    }
    const char *label() const { return cross ? "cross" : name[0] ? name : "other"; }
    template<class Print> int describe(char *buf,size_t size,Print print) const {
        if (cross || offset) return print(buf,size," l15b_first=%s@%x",label(),offset);
        if (match==Match::Unavailable) return print(buf,size," l15b_first=%s@0 l15b_aux=na",label());
        const char *relation=match==Match::Shared ? "shared" : match==Match::Equal ? "equal" :
                             match==Match::Different ? "diff" : "opaque";
        return print(buf,size," l15b_first=%s@0 l15b_aux=%u:%c/%u:%c/%s",label(),
                     unsigned(target.bytes),target.kind,unsigned(alias.bytes),alias.kind,relation);
    }
};
struct Record {
    const uint8_t *data=nullptr;
    unsigned size=0;
    // Verify the complete table and every possible alias. VRM voltage,
    // enable and mode share one 16-byte group. ARC and BCM use full words.
    static bool find(const uint8_t *db,size_t bytes,const char *name,unsigned type,Record &out,
                     RailCheck *why=nullptr,RailPeer *peer=nullptr) {
        out={};
        if (peer) *peer={};
        const auto reject=[&](RailCheck cause) {
            if (why) *why=cause;
            return false;
        };
        QcomRpmhResource r{};
        const int status=qcom_cmd_db_find(db,bytes,name,&r);
        if (status) return reject(status==QcomRpmhMissing ? RailCheck::Missing : RailCheck::Table);
        if (r.address>>16!=type || (r.address & (type==nx_wcn::Vrm ? 15u : 3u)))
            return reject(RailCheck::Route);
        const uint32_t mask=type==nx_wcn::Vrm ? 0xffff0u : ~0u;
        Record one{};
        using nx_wcn::word;
        for (unsigned i=0;i<8;++i) {
            const auto *slave=db+8+i*16;
            if (!word(slave)) break;
            const unsigned start=144u+word(slave+2), count=word(slave+6);
            if (start>bytes || count>(bytes-start)/24) return reject(RailCheck::Table);
            for (unsigned j=0;j<count;++j) {
                const auto *e=db+start+24*j;
                const uint32_t addr=word(e+16)|(uint32_t(word(e+18))<<16);
                bool same=true;
                for (unsigned k=0;k<8;++k) {
                    if (!name[k]) {
                        for (;k<8;++k) if (e[k]) same=false;
                        break;
                    }
                    if (e[k]!=uint8_t(name[k])) {same=false;break;}
                }
                if (!same && ((addr^r.address)&mask)) continue;
                if (!same) {
                    if (peer && type==nx_wcn::Vrm) {
                        peer->capture(e,word(slave),addr);
                        peer->compare(db,bytes,slave,e);
                    }
                    return reject(RailCheck::Alias);
                }
                if (one.data || addr!=r.address) return reject(RailCheck::Duplicate);
                if (word(slave)!=type) return reject(RailCheck::Route);
                const unsigned pos=144u+word(slave+4)+word(e+22), length=word(e+20);
                if (pos>bytes || length>bytes-pos) return reject(RailCheck::Table);
                one={db+pos,length};
            }
        }
        if (!one.data) return reject(RailCheck::Missing);
        out=one;
        if (why) *why=RailCheck::Ok;
        return true;
    }
    // ARC may be zero-padded. Never accept a clamped corner if the
    // requested level is above the highest supported entry.
    int corner(unsigned wanted) const {
        if (!data || size<4 || size%2 || size>2*QCOM_RPMH_MAX_LEVELS || nx_wcn::word(data)) return -1;
        int index=-1;
        bool padding=false;
        unsigned previous=0;
        for (unsigned i=1;i<size/2;++i) {
            unsigned v=nx_wcn::word(data+2*i);
            if (!v) {padding=true;continue;}
            if (padding || v<previous) return -1;
            previous=v;
            if (index<0 && v>=wanted) index=int(i);
        }
        return index;
    }
};

struct Plan {
    unsigned vrm=0,bcm=0;
    RailCheck check[railCount]{};
    static constexpr unsigned l15b=2;
    RailPeer l15bFirst{};
    bool xo=false;
    int mx=-1,cx=-1,mmcx[4]={-1,-1,-1,-1};
    nx_wcn::BcmData info[Count]{};
    static constexpr unsigned mask(unsigned i) {return i==ACV ? 8 : i==SH1 || i==CN0 ? 1 : 0;}
    void inspect(const uint8_t *db,size_t bytes) {
        *this={};
        Record r{};
        for (unsigned i=0;i<railCount;++i) {
            if (!Record::find(db,bytes,rails[i],nx_wcn::Vrm,r,&check[i],i==l15b?&l15bFirst:nullptr)) continue;
            if (r.size<4) check[i]=RailCheck::Short;
            else if ((r.data[0]&15u)!=1) check[i]=RailCheck::Kind;
            else vrm|=1u<<i;
        }
        xo=Record::find(db,bytes,"xo.lvl",nx_wcn::Arc,r) &&
            !(r.size&1u) && r.size<=2*QCOM_RPMH_MAX_LEVELS;
        // Vendor VDD_MXA_LEVEL resolves to mx.lvl on every base DTB.
        if (Record::find(db,bytes,"mx.lvl",nx_wcn::Arc,r)) mx=r.corner(384);
        if (Record::find(db,bytes,"cx.lvl",nx_wcn::Arc,r)) cx=r.corner(256);
        // Linux mdss_dp0, RBR/HBR/HBR2/HBR3. These are ARC *indices*.
        if (Record::find(db,bytes,"mmcx.lvl",nx_wcn::Arc,r)) {
            constexpr unsigned level[]={56,64,192,256};
            for (unsigned j=0;j<4;++j) mmcx[j]=r.corner(level[j]);
        }
        for (unsigned i=0;i<Count;++i) {
            if (!Record::find(db,bytes,links[i],nx_wcn::Bcm,r) || r.size!=8 || r.data[7]) continue;
            const auto *p=r.data;
            const uint32_t unit=nx_wcn::word(p)|(uint32_t(nx_wcn::word(p+2))<<16);
            const uint16_t width=nx_wcn::word(p+4);
            if (!mask(i) && (!unit || !width)) continue;
            info[i]={unit,width,p[6]};
            bcm|=1u<<i;
        }
    }
    static uint64_t scale(uint64_t n,unsigned denominator) {
        // Linux bcm_div rounds a *nonzero sub-unit* request up to one.
        // Others truncate. Never use this on an enable_mask BCM.
        return n && n<denominator ? 1 : n/denominator;
    }
    // Active bucket, USB-DDR + APPS-USB. Caller supplies all known
    // baselines for any real transition. The zero-peer preview is for
    // diagnostics only and cannot imply a safe release to zero.
    Traffic active(Speed speed,const Flow (&other)[Count]) const {
        if (bcm!=(1u<<Count)-1 || unsigned(speed)>unsigned(Speed::Super)) return {};
        Traffic t{};
        const bool ss=speed==Speed::Super, on=speed!=Speed::Off;
        for (unsigned i=0;i<Count;++i) {
            if (!other[i].known) return {};
            const bool config=i==CN0;
            const uint32_t avg=(!on || config) ? 0 : ss ? 1000000 : 240000;
            const uint32_t peak=!on ? 0 : config ? 40000 : ss ? 2500000 : 700000;
            const uint64_t sum=uint64_t(other[i].average)+avg;
            const uint32_t top=other[i].peak>peak ? other[i].peak : peak;
            // Mask BCMs never divide by unit/width. CN0 keepalive
            // explicitly sets *both* AMC fields, unlike SH1 or ACV.
            if (const unsigned m=mask(i)) {
                t.row[i].x=i==CN0 ? 1 : 0;
                t.row[i].y=(sum || top || i==CN0) ? uint16_t(m) : 0;
                continue;
            }
            const auto &d=info[i];
            if (!d.unit || !d.width) return {};
            const unsigned width=i==MC0 ? 4 : 16, channels=i==MC0 || i==SH0 ? 4 : 1;
            auto units=[&](uint64_t request,unsigned divisor) {
                const uint64_t value=scale(scale(request*d.width,divisor)*1000,d.unit);
                return uint16_t(value>0x3fff ? 0x3fff : value);
            };
            auto &r=t.row[i];
            r={units(sum,width*channels),units(top,width)};
            if (!r.x && !r.y && (i==SN0 || i==SH0 || i==MC0)) r={1,1};
        }
        t.valid=true;
        return t;
    }
    Traffic preview(Speed speed) const {
        Flow idle[Count]{};
        for (auto &p:idle) p.known=true;
        return active(speed,idle);
    }
};
} // namespace nx_io
