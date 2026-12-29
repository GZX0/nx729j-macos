// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, SSC over the ADSP QRTR channel. Metadata only. No register writes,
// FastRPC, stream configuration, backlight or orientation decisions here.
#pragma once
#include "QcomQrtr.h"
#include "QcomQshAls.h"

namespace nx_qsh {
enum Kind : unsigned { Light, Proximity, Accel, Gyro, Mag, Pressure, Count };
inline const char *type(unsigned kind) {
    switch (kind) {
        case Light: return "ambient_light";
        case Proximity: return "proximity";
        case Accel: return "accel";
        case Gyro: return "gyro";
        case Mag: return "mag";
        case Pressure: return "pressure";
        default: return "";
    }
}
constexpr QshSuid lookup={QSH_SUID_LOOKUP_LOW,QSH_SUID_LOOKUP_HIGH};
// The NX API only lists SUID 512 and 768. Allow an empty legacy marker
// exclusively on the lookup SUID, never on the real proximity sensor.
constexpr unsigned attrRequest=1, attrEvent=128, legacyLookupDone=769, apss=1;
// SNS_CLIENT_SVC v01.03 (A17 libsnsapi). Limits exclude the QMI header.
constexpr unsigned serviceVersion=1, maxPayload=1000, maxResponse=25;
constexpr unsigned maxReport=(3+8)+(3+2+maxPayload);
static_assert(maxReport==1016 && QCOM_QMI_HEADER==7);
constexpr uint16_t registryTx=0x100; // distinct from physical lookup transactions 1..12
inline bool valid(QshSuid id) {
    return (id.low || id.high) && !qsh_suid_eq(id,lookup);
}
struct Packet {
    uint8_t data[160]{};
    uint32_t size=0;
    bool makeRegistry() {
        // sensors.ssc.so is_registry_up asks for "registry" without
        // default_only. Unlike the Android service, do not subscribe or
        // loop until it appears. A new attempt needs another manual pass.
        size=0;
        constexpr uint8_t name[]={'r','e','g','i','s','t','r','y'};
        uint8_t inner[24]{},pb[128]{};
        qshpb_writer w{};
        qshpb_writer_init(&w,inner,sizeof inner);
        qshpb_put_bytes(&w,1,name,sizeof name);
        qshpb_put_bool(&w,2,0);
        qshpb_put_bool(&w,3,0);
        if (w.err!=QSHPB_OK) return false;
        const auto n=qsh_pb_encode_client_req_proc(pb,sizeof pb,lookup,QSH_MSGID_SUID_REQ,inner,w.pos,apss);
        if (!n || n>sizeof pb) return false;
        size=uint32_t(qsh_qmi_encode_sns_req(data,sizeof data,registryTx,pb,uint16_t(n)));
        return size!=0;
    }
    bool make(uint16_t tx,unsigned index,const QshSuid *sensor=nullptr) {
        size=0;
        if (!tx || index>=Count || (sensor && !valid(*sensor))) return false;
        uint8_t pb[128]{};
        // The existing tablet code defaults to processor 0. Use APSS=1,
        // delivery NO_WAKEUP. No jumbo reports or update registrations.
        const size_t n=sensor?
            qsh_pb_encode_client_req_proc(pb,sizeof pb,*sensor,attrRequest,nullptr,0,apss):
            qsh_pb_encode_suid_lookup_proc(pb,sizeof pb,type(index),apss);
        if (!n || n>sizeof pb) return false;
        size=uint32_t(qsh_qmi_encode_sns_req(data,sizeof data,tx,pb,uint16_t(n)));
        return size!=0;
    }
};

// Single QRTR frame only. Check lengths exactly instead of accepting an
// earlier valid field followed by a duplicate, padding or truncated TLV.
struct Message {
    bool reply=false, identified=false;
    uint64_t client=0;
    const uint8_t *payload=nullptr;
    unsigned bytes=0;
    static bool parse(const uint8_t *p,unsigned n,unsigned tx,Message &out) {
        out={};
        if (!p || n<QCOM_QMI_HEADER || n!=QCOM_QMI_HEADER+qsh_rd16(p+5)) return false;
        Message m{};
        m.reply=p[0]==QCOM_QMI_RESPONSE;
        if (n-QCOM_QMI_HEADER>(m.reply?maxResponse:maxReport)) return false;
        if (m.reply) {
            if (!tx || qsh_rd16(p+1)!=tx || qsh_rd16(p+3)!=QSH_SNS_CLIENT_REQ_MSG) return false;
        } else if (p[0]!=QCOM_QMI_INDICATION || qsh_rd16(p+3)!=QSH_SNS_CLIENT_REPORT_IND) return false;
        bool result=false, status=false;
        for (unsigned at=7;at<n;) {
            if (n-at<3) return false;
            const unsigned tag=p[at], length=qsh_rd16(p+at+1);
            at+=3;
            if (length>n-at) return false;
            const uint8_t *v=p+at;
            if (tag==(m.reply?0x10:1)) {
                if (m.identified || length!=8) return false;
                m.identified=true;
                m.client=qsh_rd32(v)|(uint64_t(qsh_rd32(v+4))<<32);
            } else if (tag==2 && !m.reply) {
                if (m.payload || length<3 || length>maxPayload+2 || qsh_rd16(v)+2u!=length) return false;
                m.payload=v+2; m.bytes=length-2;
            } else if (m.reply && tag==2) {
                if (result || length!=4 || qsh_rd32(v)) return false;
                result=true;
            } else if (m.reply && tag==0x11) {
                if (status || length!=4 || qsh_rd32(v)) return false;
                status=true;
            } else return false;
            at+=length;
        }
        if (m.reply?!result:(!m.identified || !m.payload)) return false;
        out=m;
        return true;
    }
};

// Wire-type checks are performed before reading any value. No dynamic
// allocation, recursion, or strings supplied by firmware in diagnostics.
struct Fields {
    qshpb_reader r{};
    uint32_t id=0, wire=0;
    int rc=QSHPB_OK;
    void reset(const uint8_t *data,size_t n) {
        qshpb_reader_init(&r,data,n);
        rc=QSHPB_OK;
    }
    bool next() {
        if (rc!=QSHPB_OK) return false;
        rc=qshpb_next_field(&r,&id,&wire);
        return rc==QSHPB_OK;
    }
    bool done() const { return rc==QSHPB_END; }
    bool skip() { return !qshpb_skip(&r,wire); }
    bool sub(Fields &f) { f.rc=QSHPB_OK; return !qshpb_get_submsg(&r,wire,&f.r); }
    bool bytes(const uint8_t *&data,size_t &n) { return !qshpb_get_bytes(&r,wire,&data,&n); }
    bool number(uint64_t &v) { return !qshpb_get_uint64(&r,wire,&v); }
    bool word(uint32_t &v) { return !qshpb_get_fixed32(&r,wire,&v); }
    bool wide(uint64_t &v) { return !qshpb_get_fixed64(&r,wire,&v); }
    bool suid(QshSuid &v) {
        Fields a{};
        if (!sub(a)) return false;
        bool lo=false,hi=false;
        while (a.next()) {
            if (a.id==1 && !lo && a.wide(v.low)) lo=true;
            else if (a.id==2 && !hi && a.wide(v.high)) hi=true;
            else return false;
        }
        return a.done() && lo && hi;
    }
};
inline bool equals(const uint8_t *p,size_t n,const char *expected) {
    if (!p || !n || n>64) return false;
    if (!p[n-1]) --n; // SSC strings may include a single final NUL.
    for (size_t i=0;i<n;++i) if (!expected[i] || p[i]!=uint8_t(expected[i])) return false;
    return n && !expected[n];
}
struct Event {
    uint32_t id=0;
    uint64_t ticks=0;
    const uint8_t *payload=nullptr;
    size_t length=0;
    bool decode(Fields &f) {
        bool seen=false;
        while (f.next()) {
            if (f.id==1) { if (id || !f.word(id) || !id) return false; }
            else if (f.id==2) { if (seen || !f.wide(ticks)) return false; seen=true; }
            else if (f.id==3) { if (payload || !f.bytes(payload,length)) return false; }
            else if (!f.skip()) return false;
        }
        return f.done() && id && seen && payload;
    }
};
// Do not combine fields from different events or sources. Message IDs 768
// and 769 also occur on other sensors with a different interpretation.
template<class Handler>
bool events(const Message &m,QshSuid expected,Handler handler) {
    if (!m.payload || !m.bytes || m.bytes>maxPayload || m.reply) return false;
    Fields f{};
    f.reset(m.payload,m.bytes);
    bool source=false;
    unsigned count=0;
    while (f.next()) {
        if (f.id==1) {
            QshSuid id{};
            if (source || !f.suid(id) || !qsh_suid_eq(id,expected)) return false;
            source=true;
        } else if (f.id==2) {
            Fields one{};
            Event event{};
            if (++count>16 || !f.sub(one) || !event.decode(one) || !handler(event)) return false;
        } else if (!f.skip()) return false;
    }
    return f.done() && source && count;
}
// All registry identities stay local to the metadata client. Never
// authorize sampling one of these as a physical sensor.
struct Registry {
    QshSuid ids[4]{};
    unsigned count=0;
    bool contains(QshSuid id) const {
        for (unsigned i=0;i<count;++i) if (qsh_suid_eq(ids[i],id)) return true;
        return false;
    }
    bool parse(const Event &event) {
        if (event.id!=QSH_MSGID_SUID_EVENT) return false;
        Registry next{};
        Fields f{};
        f.reset(event.payload,event.length);
        bool named=false;
        while (f.next()) {
            if (f.id==1) {
                const uint8_t *name=nullptr;
                size_t n=0;
                if (named || !f.bytes(name,n) || !equals(name,n,"registry")) return false;
                named=true;
            } else if (f.id==2) {
                QshSuid id{};
                if (next.count==4 || !f.suid(id) || !valid(id) || next.contains(id)) return false;
                next.ids[next.count++]=id;
            } else if (!f.skip()) return false;
        }
        if (!named || !f.done()) return false;
        *this=next;
        return true;
    }
};

struct Identity {
    QshSuid sensor{};
    bool present=false;
    bool parse(const Event &event,unsigned kind) {
        if (kind>=Count || event.id!=QSH_MSGID_SUID_EVENT) return false;
        Fields f{};
        f.reset(event.payload,event.length);
        bool named=false;
        while (f.next()) {
            if (f.id==1) {
                const uint8_t *name=nullptr;
                size_t n=0;
                if (named || !f.bytes(name,n) || !equals(name,n,type(kind))) return false;
                named=true;
            } else if (f.id==2) {
                if (present || !f.suid(sensor) || !valid(sensor)) return false;
                present=true;
            } else if (!f.skip()) return false;
        }
        return f.done() && named; // a matching empty result is not a timeout
    }
};

enum Model : unsigned { Unknown, Stk, Lsm, Icm, Ak, Lps };
inline const char *modelName(Model model) {
    return model==Stk?"stk3":model==Lsm?"lsm6":model==Icm?"icm4":model==Ak?"ak09":
           model==Lps?"lps2":"unknown";
}
inline Model modelFor(const uint8_t *p,size_t n) {
    // Exact family tokens from the board registry. A bare four-character
    // hint embedded in an unrelated name must not authorize a trial.
    if (!p || n<7 || n>80) return Unknown;
    if (!p[n-1]) --n;
    auto alnum=[](uint8_t c) {
        return (c>='0' && c<='9') || (c>='a' && c<='z') || (c>='A' && c<='Z');
    };
    for (size_t i=0;i<n;++i) if (p[i]<0x20 || p[i]>0x7e) return Unknown;
    Model result=Unknown;
    for (size_t i=0;i+7<=n;++i) {
        if (i && alnum(p[i-1])) continue;
        auto matches=[&](const char *pattern) {
            size_t j=0;
            for (;pattern[j];++j) {
                if (j>=n-i) return false;
                unsigned c=p[i+j];
                if (c>='A' && c<='Z') c+=32;
                if (c!=unsigned(pattern[j]) && !(pattern[j]=='x' && c>='0' && c<='9')) return false;
            }
            return i+j==n || !alnum(p[i+j]);
        };
        const Model m=matches("stk3a7x")?Stk:matches("lsm6dso")?Lsm:matches("icm4x6xx")?Icm:
                      matches("ak0991x")?Ak:matches("lps22df")?Lps:Unknown;
        if (m==Unknown) continue;
        if (result!=Unknown) return Unknown;
        result=m;
    }
    return result;
}
struct Attributes {
    Model model=Unknown;
    unsigned seen=0;
    bool available=false, physical=false, incompatible=false, dri=false;
    bool hasDri() const { return bool(seen&(1u<<13)); }
    bool hwZero=false, bodyZero=false;
    uint32_t rate=0; // smallest advertised positive rate in [1,15] Hz, IEEE-754 bits
    unsigned mode=3; // 0 streaming, 1 on-change, 2 one-shot, 3 unknown
    bool parse(const Event &event,unsigned kind) {
        if (event.id!=attrEvent || kind>=Count) return false;
        Fields list{};
        list.reset(event.payload,event.length);
        while (list.next()) {
            if (list.id!=1) { if (!list.skip()) return false; continue; }
            Fields attr{}, value{};
            if (!list.sub(attr)) return false;
            bool hasId=false,hasValue=false;
            uint64_t id=0;
            while (attr.next()) {
                if (attr.id==1) { if (hasId || !attr.number(id)) return false; hasId=true; }
                else if (attr.id==2) { if (hasValue || !attr.sub(value)) return false; hasValue=true; }
                else if (!attr.skip()) return false;
            }
            if (!attr.done() || !hasId || !hasValue) return false;
            if (id!=0 && id!=2 && id!=3 && id!=6 && id!=13 && id!=16 && id!=18 &&
                id!=19 && id!=21 && id!=30) continue;
            const unsigned bit=1u<<id;
            if (seen&bit) return false;
            if (id==6) {
                unsigned count=0;
                while (value.next()) {
                    Fields item{};
                    uint32_t bits=0;
                    if (++count>64 || value.id!=1 || !value.sub(item) || !item.next() ||
                        item.id!=3 || !item.word(bits) || item.next() || !item.done() ||
                        bits>=0x7f800000u) return false;
                    if (bits>=0x3f800000u && bits<=0x41700000u && (!rate || bits<rate)) rate=bits;
                }
                if (!value.done()) return false;
                seen|=bit;
                continue;
            }
            if (id==19) {
                // RIGID_BODY is a list. Only an unambiguous single body
                // zero matches the main unit in the NX729J MTP registry.
                unsigned count=0;
                uint64_t number=0;
                while (value.next()) {
                    Fields item{};
                    if (++count>16 || value.id!=1 || !value.sub(item) || !item.next() ||
                        item.id!=4 || !item.wide(number) || item.next() || !item.done()) return false;
                }
                if (!count || !value.done()) return false;
                bodyZero=count==1 && !number;
                seen|=bit;
                continue;
            }
            Fields d{};
            if (!value.next() || value.id!=1 || !value.sub(d) || value.next() || !value.done() || !d.next())
                return false;
            if (id==0 || id==2) {
                const uint8_t *text=nullptr;
                size_t n=0;
                if (d.id!=2 || !d.bytes(text,n)) return false;
                if (id==2 && !equals(text,n,type(kind))) return false;
                if (!id) model=modelFor(text,n);
            } else if (id==16 || id==18) {
                uint64_t number=0;
                if (d.id!=4 || !d.wide(number)) return false;
                if (id==18) hwZero=!number;
                else if (number<=2) mode=unsigned(number);
                else return false;
            } else {
                uint64_t b=0;
                if (d.id!=5 || !d.number(b) || b>1) return false;
                if (id==3) available=b!=0;
                else if (id==13) dri=b!=0;
                else if (id==30) incompatible=b!=0;
                else physical=b!=0;
            }
            if (d.next() || !d.done()) return false;
            seen|=bit;
        }
        return list.done();
    }
    bool complete() const { return (seen&12)==12; } // exact TYPE and AVAILABLE
};
} // namespace nx_qsh
