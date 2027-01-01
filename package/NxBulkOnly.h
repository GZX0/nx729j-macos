// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB Mass Storage Bulk-Only Transport rev 1.0, sections 3, 5 and 6.
// One LUN 0, direct access, 512-byte media, SCSI transparent, no UAS.
// The only Bulk OUT traffic is a 31-byte CBW for one of five commands.
#pragma once
#include "NxMediaCheck.h"

namespace nx_usb::bot {
struct Bulk {
    unsigned target=0,burst=0;
    bool parse(const uint8_t *p,bool input) {
        if (target || p[0]!=7 || p[1]!=5 || (p[2]&0xf0)!=(input?128:0) ||
            !(p[2]&15) || p[3]!=2 || media::le16(p+4)!=1024 || p[6] ||
            p[7]!=6 || p[8]!=0x30 || p[9]>15 || p[10] || p[11] || p[12]) return false;
        target=((p[2]&15)<<1)|unsigned(input);
        burst=p[9];
        return true;
    }
};
struct Config {
    Bulk in{},out{};
    unsigned number=0,ma=0;
    static constexpr unsigned bytes=44;
    static bool device(const uint8_t (&p)[18],unsigned speed) {
        const auto bcd=media::le16(p+2);
        return (speed==4 || speed==5) && p[0]==18 && p[1]==1 &&
            (bcd==0x300 || bcd==0x310 || bcd==0x320) && (speed==4 || bcd>=0x310) &&
            !p[4] && !p[5] && !p[6] && p[7]==9 && media::le16(p+8) &&
            media::le16(p+8)!=65535 && p[17]==1;
    }
    static bool header(const uint8_t (&p)[9]) {
        // 500 mA ceiling with 8 mA configuration units. Never switch a
        // downstream outlet or change a PD contract to meet a budget.
        return p[0]==9 && p[1]==2 && media::le16(p+2)==bytes && p[4]==1 &&
            p[5] && (p[7]&0x9f)==0x80 && p[8]<=62;
    }
    static bool parse(const uint8_t (&h)[9],const uint8_t (&p)[bytes],Config &config) {
        config={};
        if (!header(h)) return false;
        for (unsigned i=0;i<sizeof h;++i) if (p[i]!=h[i]) return false;
        if (p[9]!=9 || p[10]!=4 || p[11] || p[12] || p[13]!=2 || p[14]!=8 ||
            p[15]!=6 || p[16]!=0x50) return false;
        Config v{};
        const bool firstIn=p[20]&128;
        if (!v.in.parse(p+(firstIn?18:31),true) || !v.out.parse(p+(firstIn?31:18),false))
            return false;
        v.number=h[5]; v.ma=h[8]*8u;
        config=v;
        return true;
    }
};
enum Stage : unsigned { Idle, Inquiry, Ready, Sense, Capacity, Verify, Complete };
struct Trace {
    Stage stage=Idle;
    media::Proof proof{};
    unsigned commands=0,answers=0,code=0;
    bool verified() const {
        return stage==Complete && commands && commands==answers && !code && proof.complete();
    }
};
struct Cbw {
    static constexpr unsigned bytes=31;
    uint8_t p[bytes]{};
    enum Op : unsigned { Test=0, Error=3, Identify=0x12, Size=0x25, Read=0x28 };
    static constexpr unsigned maxCommands=24;
    static uint32_t be32(media::Page a) {
        return (unsigned(a[0])<<24)|(unsigned(a[1])<<16)|(unsigned(a[2])<<8)|a[3];
    }
    bool make(Op op,unsigned tag,unsigned lba=0,unsigned n=0) {
        if (p[0] || !tag || tag>maxCommands || (op!=Read && (n || lba))) return false;
        unsigned bytesIn=0;
        switch(op) {
            case Test: break;
            case Error: bytesIn=18; break;
            case Identify: bytesIn=36; break;
            case Size: bytesIn=8; break;
            case Read:
                if (!n || n>media::burst || lba>UINT32_MAX-n) return false;
                bytesIn=n*media::sector;
                p[17]=uint8_t(lba>>24);p[18]=uint8_t(lba>>16);
                p[19]=uint8_t(lba>>8);p[20]=uint8_t(lba);
                p[23]=uint8_t(n);
                break;
            default: return false;
        }
        p[0]=0x55;p[1]=0x53;p[2]=0x42;p[3]=0x43;
        p[4]=uint8_t(tag);p[8]=uint8_t(bytesIn);p[9]=uint8_t(bytesIn>>8);
        p[12]=0x80;p[14]=(op==Read || op==Size)?10:6;p[15]=uint8_t(op);
        if (op==Error || op==Identify) p[19]=uint8_t(bytesIn);
        return true;
    }
    unsigned size() const {return media::le32(p+8);}
    bool valid(unsigned tag) const {
        Cbw check{};
        const auto op=Op(p[15]);
        if (!check.make(op,tag,op==Read?be32(p+17):0,op==Read?p[23]:0)) return false;
        for (unsigned j=0;j<bytes;++j) if (p[j]!=check.p[j]) return false;
        return true;
    }
};
struct Reply {
    media::Page data=nullptr;
    media::Page status=nullptr;
};
template<class Wire> class Session {
    Wire &wire;
    Trace &t;
    unsigned limit=0;
    media::Page issue(Cbw::Op op,unsigned lba=0,unsigned n=0) {
        Cbw cbw{};
        if (t.code || t.commands!=t.answers || !cbw.make(op,t.commands+1,lba,n)) return nullptr;
        ++t.commands;
        Reply reply=wire.exchange(cbw);
        // Require exactly one CSW on the IN pipe, with our tag and no
        // untransferred data. No reset recovery, stalled pipe reuse,
        // reading raw diagnostics or interpreting a CSW as SCSI payload.
        if (!reply.data || !reply.status || media::le32(reply.status)!=0x53425355 ||
            media::le32(reply.status+4)!=t.commands || media::le32(reply.status+8) ||
            reply.status[12]>1) return nullptr;
        ++t.answers;
        t.code=reply.status[12];
        return t.code?nullptr:reply.data;
    }
    bool ready() {
        for (unsigned attempt=0;attempt<3;++attempt) {
            t.stage=Ready;
            if (issue(Cbw::Test)) return true;
            if (t.code!=1 || attempt==2) return false;
            t.code=0;
            t.stage=Sense;
            const auto p=issue(Cbw::Error);
            if (!p || (p[0]&127)!=0x70 || (p[2]&0xf0) || p[7]<6 ||
                !((p[2]==6 && (p[12]==0x28 || p[12]==0x29)) ||
                  (p[2]==2 && p[12]==4 && p[13]==1)) || !wire.settle()) return false;
        }
        return false;
    }
    // Only the fixed marker reader can request sectors. It cannot call
    // exchange() directly or issue arbitrary command descriptor blocks.
    friend class media::Verify<Session>;
    media::Page read(unsigned lba,unsigned n) {
        if (t.stage!=Verify || !n || n>media::burst || lba>=limit || n>limit-lba) return nullptr;
        return issue(Cbw::Read,lba,n);
    }
public:
    Session(Wire &w,Trace &tr):wire(w),t(tr) {}
    Session(const Session &)=delete;
    bool run() {
        if (t.stage!=Idle || t.commands || t.answers || t.code || t.proof.stage!=media::Idle) return false;
        t.stage=Inquiry;
        const auto d=issue(Cbw::Identify);
        if (!d || d[0] || (d[1]&127) || (d[3]&15)!=2 || d[4]<31 || !ready()) return false;
        t.stage=Capacity;
        const auto p=issue(Cbw::Size);
        if (!p || Cbw::be32(p+4)!=media::sector || Cbw::be32(p)==UINT32_MAX) return false;
        limit=Cbw::be32(p)+1u;
        t.stage=Verify;
        if (!media::Verify<Session>(*this,t.proof,limit).run()) return false;
        t.stage=Complete;
        return t.verified();
    }
};
} // namespace nx_usb::bot
