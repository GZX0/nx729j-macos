// SPDX-License-Identifier: BSD-2-Clause-Patent
// One read-only USB test file. No mounted volume, arbitrary path, byte
// ranges or data returned to the caller. The reader owns one 16 KiB
// bounce buffer until read() returns the *next* completed transfer.
#pragma once
#include <stdint.h>

namespace nx_usb::media {
constexpr unsigned sector=512, sectors=128, sample=sector*sectors;
constexpr unsigned burst=32, directorySectors=8;
static_assert(sectors%burst==0 && sector*burst==16384,"transfer boundary");
// Public test pattern, equal to scripts/nx729j-marker.py. Each sector
// carries its own position, including in the first and last bytes.
constexpr uint8_t expected(unsigned i) {
    const auto k=i/sector, n=i%sector;
    return uint8_t((n*73u+(n>>3)+(n>>8)*37u+0x29u)^(k*157u));
}
enum Stage : unsigned { Idle, Layout, Directory, Chain, Payload, Recheck, Verified };
struct Proof {
    Stage stage=Idle;
    unsigned transfers=0,matched=0;
    bool complete() const {return stage==Verified && matched==sample;}
};
using Page=const volatile uint8_t *;
inline uint32_t le16(Page p) {return uint32_t(p[0])|(uint32_t(p[1])<<8);}
inline uint32_t le32(Page p) {return le16(p)|(le16(p+2)<<16);}
struct Volume {
    unsigned start=0,size=0,spc=0,clusters=0,fat=0,fats=0,span=0;
    unsigned root=0,directory=0,data=0,here=0;
    bool wide=false;
    bool same(const Volume &v) const {
        return start==v.start && size==v.size && spc==v.spc && clusters==v.clusters &&
            fat==v.fat && fats==v.fats && span==v.span && root==v.root &&
            directory==v.directory && data==v.data && here==v.here && wide==v.wide;
    }
    // Reject hybrids, additional partitions, extended partitions, exFAT,
    // NTFS, GPT and anything that would require READ CAPACITY(16).
    static bool boot(Page p) {
        return p && le16(p+510)==0xaa55 && (p[0]==0xe9 || (p[0]==0xeb && p[2]==0x90)) &&
            le16(p+11)==sector && (p[21]==0xf0 || p[21]>=0xf8);
    }
    static bool partition(Page p,unsigned limit,unsigned &base,unsigned &count,unsigned &type) {
        if (!p || le16(p+510)!=0xaa55 || (p[446]&127)) return false;
        for (unsigned j=462;j<510;++j) if (p[j]) return false;
        type=p[450];
        base=le32(p+454);
        count=le32(p+458);
        return (type==4 || type==6 || type==14 || type==11 || type==12) &&
            base && base<limit && count && count<=limit-base;
    }
    bool parse(Page p,unsigned base,unsigned count,unsigned type) {
        if (!boot(p) || !count || count>UINT32_MAX-base ||
            (base && le32(p+28)!=base)) return false;
        start=base; spc=p[13]; fats=p[16];
        const auto reserved=le16(p+14), entries=le16(p+17);
        const auto small=le16(p+19), big=le32(p+32);
        if (!reserved || !spc || spc>128 || (spc&(spc-1)) ||
            !fats || fats>2 || ((small==0)==(big==0))) return false;
        size=small?small:big;
        if (size>count || size<=reserved) return false;
        span=le16(p+22);
        wide=!span;
        if (type && (type==11 || type==12)!=wide) return false;
        if (wide) {
            if (entries || small || le16(p+40) || le16(p+42)) return false;
            span=le32(p+36); here=le32(p+44);
        } else if (!entries || (entries&15)) return false;
        if (!span || span>(size-reserved)/fats) return false;
        fat=base+reserved;
        const unsigned end=base+size;
        root=fat+fats*span;
        if (entries/16>end-root) return false;
        data=root+entries/16;
        clusters=(end-data)/spc;
        if (clusters<4085 || clusters>=0x0ffffff5u || wide!=(clusters>=65525) ||
            (uint64_t(clusters)+2)*(wide?4u:2u)>uint64_t(span)*sector) return false;
        if (wide) {
            if (!valid(here)) return false;
            root=data+(here-2)*spc;
        }
        directory=wide?spc:entries/16;
        if (directory>directorySectors) directory=directorySectors;
        return directory && root<end && directory<=end-root;
    }
    bool valid(unsigned id) const {
        return id>=2 && id<(wide?0x0ffffff0u:0xfff0u) && id-2<clusters;
    }
};

template<class Reader> class Verify {
    Reader &io;
    Proof &out;
    const unsigned limit;
    Page read(unsigned lba,unsigned n) {
        if (!n || n>burst || lba>=limit || n>limit-lba || out.transfers>=22) return nullptr;
        ++out.transfers;
        return io.read(lba,n);
    }
    bool volume(Volume &v) {
        Page p=read(0,1);
        unsigned start=0,count=limit,type=0;
        if (!Volume::boot(p)) {
            if (!Volume::partition(p,limit,start,count,type)) return false;
            p=read(start,1);
        }
        return v.parse(p,start,count,type);
    }
    unsigned locate(const Volume &v) {
        const Page page=read(v.root,v.directory);
        if (!page) return 0;
        constexpr char name[]="NX729J  BIN";
        unsigned file=0;
        bool longName=false;
        for (unsigned j=0;j<v.directory*sector;j+=32) {
            const auto p=page+j;
            if (!p[0]) break;
            if (p[0]==0xe5) {longName=false;continue;}
            if (p[11]==15) {longName=true;continue;}
            bool match=true;
            for (unsigned i=0;i<11;++i) if (p[i]!=uint8_t(name[i])) match=false;
            if (match) {
                if (file || longName || (p[11]&~0x21u) || le32(p+28)!=sample) return 0;
                file=le16(p+26)|(le16(p+20)<<16);
                if (!v.valid(file) || !v.valid(file+sectors/v.spc-1) ||
                    (v.wide && v.here>=file && v.here-file<sectors/v.spc)) return 0;
            }
            longName=false;
        }
        return file;
    }
    // A freshly copied marker must be contiguous. Verify every link
    // and end marker on *both* copies before touching its first byte.
    bool chain(const Volume &v,unsigned first) {
        const auto step=v.wide?4u:2u, entries=sectors/v.spc;
        const unsigned start=first/(sector/step), off=(first%(sector/step))*step;
        const unsigned n=(off+entries*step+sector-1)/sector;
        if (start>=v.span || n>v.span-start || n>2) return false;
        for (unsigned copy=0;copy<v.fats;++copy) {
            const Page page=read(v.fat+copy*v.span+start,n);
            if (!page) return false;
            for (unsigned i=0;i<entries;++i) {
                const Page p=page+off+i*step;
                const auto next=v.wide?le32(p)&0x0fffffffu:le16(p);
                if (i+1==entries ? next<(v.wide?0x0ffffff8u:0xfff8u) : next!=first+i+1)
                    return false;
            }
        }
        return true;
    }
public:
    Verify(Reader &reader,Proof &proof,unsigned blocks):io(reader),out(proof),limit(blocks) {}
    bool run() {
        if (out.stage!=Idle || out.matched || out.transfers || limit<4096) return false;
        out.stage=Layout;
        Volume v{};
        if (!volume(v)) return false;
        out.stage=Directory;
        const auto first=locate(v);
        if (!first) return false;
        out.stage=Chain;
        if (!chain(v,first)) return false;
        const auto lba=v.data+(first-2)*v.spc;
        if (lba<v.data || lba>=v.start+v.size || v.start+v.size-lba<sectors) return false;
        out.stage=Payload;
        for (unsigned pos=0;pos<sectors;pos+=burst) {
            const Page p=read(lba+pos,burst);
            if (!p) return false;
            unsigned different=0;
            for (unsigned j=0;j<burst*sector;++j) different|=unsigned(p[j]^expected(pos*sector+j));
            if (different) return false;
            out.matched+=burst*sector;
        }
        out.stage=Recheck;
        Volume again{};
        if (!volume(again) || !again.same(v) || locate(again)!=first || !chain(again,first)) return false;
        out.stage=Verified;
        return true;
    }
};
} // namespace nx_usb::media
