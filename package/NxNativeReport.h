// SPDX-License-Identifier: BSD-2-Clause-Patent
// Check HID 1.11 report framing before making the physical descriptor
// available to the system. Never translate keys, motion, button state or IDs.
#pragma once
#include "NxHubHid.h"
namespace nx_usb::xhci::native {
class Framing {
    struct Layout {
        uint8_t id=0;
        unsigned bits=0;
    } formats[16]{};
    unsigned used=0;
    bool tagged=false,leds=false;
public:
    bool parse(const uint8_t *p,unsigned n,const hid::Endpoint &ep) {
        *this={};
        if (!p || !n || n>hid::Device::maxBytes || ep.reportBytes!=n ||
            (ep.protocol!=hid::Keyboard && ep.protocol!=hid::Mouse) || !ep.packet || ep.packet>64)
            return false;
        struct Global {unsigned page,size,count,id;} g{},stack[4]{};
        unsigned depth=0,level=0,usage=0,apps=0;
        bool main=false;
        unsigned low=0,high=0,ledStage=0;
        bool otherLocal=false;
        for (unsigned off=0;off<n;) {
            const unsigned head=p[off++],tag=head>>4,type=(head>>2)&3;
            unsigned size=head&3;
            if (size==3) size=4;
            if (head==0xfe || type==3 || n-off<size) return false;
            unsigned v=0;
            for (unsigned i=0;i<size;++i) v|=unsigned(p[off++])<<(8*i);
            if (type==1) {
                switch(tag) {
                case 0: if (!size || v>65535) return false;g.page=v;break;
                case 1:case 2:case 3:case 4:case 5:case 6: if (!size) return false;break;
                case 7: if (!size || !v || v>32) return false;g.size=v;break;
                case 8: if (size!=1 || !v || (used && !tagged)) return false;g.id=v;tagged=true;break;
                case 9: if (!size || !v || v>512) return false;g.count=v;break;
                case 10: if (size || depth==4) return false;stack[depth++]=g;break;
                case 11: if (size || !depth) return false;g=stack[--depth];break;
                default:return false;
                }
                continue;
            }
            if (type==2) {
                if (!size || tag>9 || tag==6) return false;
                const auto code=size==4?v:(g.page<<16)|v;
                if (!tag && !level && !usage) usage=code;
                if (tag==1 && !low) low=code;
                else if (tag==2 && !high) high=code;
                else otherLocal=true;
                continue;
            }
            if (tag==10) {
                if (size!=1 || level==8) return false;
                if (!level) {
                    if (++apps>1 || v!=1 || usage!=(ep.protocol==hid::Keyboard?0x10006u:0x10002u))
                        return false;
                }
                ++level;
            } else if (tag==12) {
                if (size || !level) return false;
                --level;
            } else {
                if (!level || (tag!=8 && tag!=9 && tag!=11) || !size ||
                    !g.size || !g.count || g.size*g.count>512 || (tagged && !g.id)) return false;
                if (tag==9) {
                    // Recognize exactly LED page usages 1..5 with
                    // three constant padding bits and no Report ID.
                    if (!ledStage && !g.id && g.page==8 && g.size==1 && g.count==5 &&
                        v==2 && !otherLocal && low==0x80001 && high==0x80005) ledStage=1;
                    else if (ledStage==1 && !g.id && (v&1) && g.size*g.count==3) ledStage=2;
                    else ledStage=3;
                }
                if (tag==8) {
                    unsigned i=0;
                    while (i<used && formats[i].id!=g.id) ++i;
                    if (i==used) {
                        if (i==16) return false;
                        formats[used++].id=uint8_t(g.id);
                    }
                    formats[i].bits+=g.size*g.count;
                    if (formats[i].bits>8*(ep.packet-unsigned(tagged))) return false;
                    if (!(v&1)) main=true;
                }
            }
            usage=low=high=0;otherLocal=false;
        }
        const bool valid=!depth && !level && used && main;
        leds=valid && !tagged && ep.protocol==hid::Keyboard && ledStage==2;
        return valid;
    }
    bool hasIds() const {return tagged;}
    bool indicators() const {return leds;}
    bool matches(const uint8_t *p,unsigned n) const {
        if (!p || !n) return false;
        const unsigned id=tagged?p[0]:0u;
        for (unsigned i=0;i<used;++i) if (formats[i].id==id)
            return (formats[i].bits+7)/8+unsigned(tagged)==n;
        return false;
    }
};
} // namespace nx_usb::xhci::native
