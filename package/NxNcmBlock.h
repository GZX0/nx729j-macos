// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J USB network profile. Validate a complete, bounded NTB16 before
// admitting the first frame to IONetworkingFamily. No partial delivery.
// The associated DWC3 OUT endpoint is idle and still owns its buffer.
#pragma once
#include <stdint.h>

namespace nx_usb::ncm {
inline constexpr unsigned BlockSize=16384, FrameSize=1514, FrameCount=32;
inline constexpr uint8_t Device[6]={0x02,0x4e,0x58,0x72,0x9a,0x01};
inline constexpr uint8_t Peer[6]  ={0x02,0x4e,0x58,0x72,0x9a,0x02};
inline bool valid(const uint8_t *p,unsigned got) {
    if (!p || got<12 || got>BlockSize) return false;
    const auto u16=[&](unsigned i) {return unsigned(p[i])|(unsigned(p[i+1])<<8);};
    if (u16(0)!=0x434eu || u16(2)!=0x484du || u16(4)!=12) return false;
    const unsigned block=u16(8)?u16(8):got;
    unsigned ndp=u16(10);
    if (block<12 || block>got || !ndp) return false;
    // NTH, at most eight NDP lists and at most 32 frames. The intervals
    // must be disjoint even when a later NDP follows its first datagram.
    struct Span {uint16_t first,last;};
    Span spans[1+8+FrameCount]={{0,12}};
    unsigned count=1,frames=0;
    const auto claim=[&](unsigned at,unsigned size) {
        if (!size || size>block || at>block-size || count>=sizeof(spans)/sizeof(*spans)) return false;
        for (unsigned i=0;i<count;++i)
            if (at<spans[i].last && at+size>spans[i].first) return false;
        spans[count++]={uint16_t(at),uint16_t(at+size)};
        return true;
    };
    for (unsigned n=0;ndp;++n) {
        if (n==8 || (ndp&3) || ndp+16>block || u16(ndp)!=0x434eu || u16(ndp+2)!=0x304du) return false;
        const unsigned len=u16(ndp+4);
        if (len<16 || (len&3) || !claim(ndp,len)) return false;
        bool done=false;
        for (unsigned entry=ndp+8;entry<ndp+len;entry+=4) {
            const unsigned at=u16(entry),size=u16(entry+2);
            if (!at && !size) {done=true;continue;}
            if (done || !at || size<14 || size>FrameSize || ++frames>FrameCount || !claim(at,size)) return false;
        }
        if (!done) return false;
        ndp=u16(ndp+6);
    }
    return frames!=0;
}
} // namespace nx_usb::ncm
