// SPDX-License-Identifier: BSD-2-Clause-Patent
// HID 1.11 sections 6.2.2 and 7.2.6. A USB report descriptor is input
// to this bounded decoder only. Never publish it as an IOHID descriptor.
#pragma once
#include <stdint.h>

namespace nx_usb::xhci::hid {
struct Pointer {
    struct Axis {
        uint16_t bit=0;
        uint8_t width=0;
        bool symmetric=false;
        static int32_t signedValue(uint32_t value,unsigned width) {
            const uint32_t sign=uint32_t(1)<<(width-1);
            if (!(value&sign)) return int32_t(value);
            return -1-int32_t(~value & (sign-1));
        }
        static unsigned bits(const uint8_t *p,unsigned start,unsigned n) {
            unsigned v=0;
            for (unsigned i=0;i<n;++i)
                v|=unsigned((p[(start+i)/8]>>((start+i)%8))&1)<<i;
            return v;
        }
        bool read(const uint8_t *p,uint8_t &v) const {
            v=0;
            if (!width) return true;
            const int32_t x=signedValue(bits(p,bit,width),width);
            if (symmetric && x==-(1<<(width-1))) return false;
            v=uint8_t(x>127?127:x< -127?-127:x);
            return true;
        }
    };
    Axis x{},y{},wheel{};
    uint16_t buttonBit=0;
    uint8_t buttons=0,id=0,length=0;
    bool active() const { return length!=0; }
    // The single report is normalized to five buttons and three relative
    // axes. A boot packet is never inferred from a bad report-mode frame.
    bool decode(const uint8_t *wire,unsigned n,uint8_t (&frame)[4]) const {
        if (!active() || !wire || n!=length || (id && *wire!=id)) return false;
        const auto *p=wire+unsigned(id!=0);
        frame[0]=uint8_t(Axis::bits(p,buttonBit,buttons)&31);
        return x.read(p,frame[1]) && y.read(p,frame[2]) && wheel.read(p,frame[3]);
    }
    static constexpr unsigned maxBytes=512;
    static bool candidate(unsigned size,unsigned packet) {
        return size>=32 && size<=maxBytes && packet>=3 && packet<=64;
    }
    // Accept one mouse application, optionally a physical Pointer
    // collection and one report ID. Unsupported descriptors stay in
    // boot protocol. The transfer itself must complete at its exact size.
    bool parse(const uint8_t *body,unsigned size,unsigned packet) {
        *this={};
        if (!body || !candidate(size,packet)) return false;
        Pointer out{};
        struct Local {
            unsigned usage[8]{};
            unsigned n=0,first=0;
        } local;
        unsigned depth=0,offset=0,page=0,width=0,count=0;
        int32_t lo=0,hi=0;
        bool opened=false;
        for (unsigned i=0;i<size;) {
            const unsigned head=body[i++];
            const unsigned bytes=(head&3)==3?4u:head&3;
            if (bytes>size-i || (opened && depth==0)) return false;
            uint32_t a=0;
            for (unsigned j=0;j<bytes;++j) a|=uint32_t(body[i++])<<(8*j);
            // Long items, push/pop, delimiters, alternate reports, feature
            // controls and vendor-defined fields cannot extend this subset.
            if (!bytes && head!=0xc0) return false;
            switch (head&0xfc) {
            case 0x04: // Usage page
                if (local.n || local.first || (a!=1 && a!=9)) return false;
                page=a; continue;
            case 0x14: lo=Axis::signedValue(a,8*bytes); continue;
            case 0x24:
                if (lo>=0 && a>INT32_MAX) return false;
                hi=lo<0 ? Axis::signedValue(a,8*bytes) : int32_t(a); continue;
            case 0x74: if (!a || a>32) return false; width=a; continue;
            case 0x94: if (!a || a>64) return false; count=a; continue;
            case 0x84:
                if (offset || out.id || !a || a>255 || bytes!=1) return false;
                out.id=uint8_t(a); continue;
            case 0x08:
                if (local.first || local.n>=8 || !a || a>255) return false;
                local.usage[local.n++]=a; continue;
            case 0x18:
                if (local.n || local.first || !a || a>255) return false;
                local.first=a; continue;
            case 0x28:
                if (!local.first || a<local.first || a>local.first+7) return false;
                for (unsigned k=local.first;k<=a;++k) local.usage[local.n++]=k;
                local.first=0; continue;
            case 0xa0:
                if (page!=1 || local.first || local.n!=1 || depth>1 ||
                    (depth==0 ? a!=1 || local.usage[0]!=2 : a!=0 || local.usage[0]!=1))
                    return false;
                ++depth; opened=true; break;
            case 0xc0:
                if (bytes || !depth || local.first || local.n) return false;
                --depth; break;
            case 0x80: {
                if (!depth || !count || !width || local.first ||
                    offset+count*width>packet*8) return false;
                if ((a==1 || a==3) && !local.n) { offset+=width*count; break; }
                if (local.n!=count) return false;
                if (page==9 && a==2 && width==1 && lo==0 && hi==1) {
                    if (out.buttons || count<2 || count>8) return false;
                    for (unsigned k=0;k<count;++k) if (local.usage[k]!=k+1) return false;
                    out.buttons=uint8_t(count); out.buttonBit=uint16_t(offset);
                } else if (page==1 && a==6 && (width==8 || width==12 || width==16)) {
                    const int32_t max=(1<<(width-1))-1;
                    if (hi!=max || (lo!= -max-1 && lo!= -max)) return false;
                    for (unsigned k=0;k<count;++k) {
                        const unsigned code=local.usage[k];
                        Axis *axis=code==0x30?&out.x:code==0x31?&out.y:code==0x38?&out.wheel:nullptr;
                        if (!axis || axis->width) return false;
                        *axis={uint16_t(offset+k*width),uint8_t(width),lo== -max};
                    }
                } else return false;
                offset+=width*count; break;
            }
            default: return false;
            }
            local={};
        }
        const unsigned n=(offset/8)+unsigned(out.id!=0);
        if (!opened || depth || (offset&7) || !out.x.width || !out.y.width ||
            !out.buttons || (!out.wheel.width && out.buttons<=3) || n>packet) return false;
        out.length=uint8_t(n); *this=out;
        return true;
    }
};
static_assert(sizeof(Pointer)<=20,"per-port pointer storage");
} // namespace nx_usb::xhci::hid
