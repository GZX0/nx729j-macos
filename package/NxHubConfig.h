// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB 2.0 / 3.x chapters 9 & 11. Addressed state only. The class-specific
// hub descriptor, port count and power switching require configuration and
// are intentionally absent. See Linux 6.18.66 drivers/usb/core/{config,hub}.c.
#pragma once
#include <stdint.h>

namespace nx_usb::xhci {
struct HubConfig {
    // One hub interface. HS hubs can present a second setting for multi-TT.
    // SS interrupt IN has a mandatory companion. No opaque vendor records.
    static constexpr unsigned headerBytes=9, maxBytes=9+2*(9+7);
    unsigned number=0, protocol=0, endpoint=0, packet=0, interval=0, maxMa=0;
    bool selfPowered=false, remoteWake=false, multiTt=false;
    static unsigned le16(const uint8_t *p) { return unsigned(p[0]) | (unsigned(p[1])<<8); }
    static unsigned size(const uint8_t (&p)[headerBytes], unsigned speed, unsigned protocol) {
        if (p[0]!=9 || p[1]!=2 || p[4]!=1 || !p[5] ||
            (p[7]&0x9f)!=0x80 || (speed!=3 && speed!=4 && speed!=5)) return 0;
        // bMaxPower is in 2 mA units at HS and 8 mA at SS. It is a
        // declaration for this configuration, never a current measurement.
        if (speed==3 ? (protocol>2 || p[8]>250) : (protocol!=3 || p[8]>112)) return 0;
        const unsigned bytes=speed!=3 ? 31 : protocol==2 ? maxBytes : 25;
        return le16(p+2)==bytes ? bytes : 0;
    }
    static bool parse(const uint8_t (&header)[headerBytes],const uint8_t *p,unsigned n,unsigned speed,
                      unsigned deviceProtocol,HubConfig &out) {
        out={};
        if (!p || n<headerBytes || n>maxBytes || size(header,speed,deviceProtocol)!=n) return false;
        for (unsigned i=0;i<headerBytes;++i) if (header[i]!=p[i]) return false;
        const bool ss=speed!=3;
        HubConfig info{};
        info.number=p[5]; info.protocol=deviceProtocol; info.multiTt=deviceProtocol==2;
        info.selfPowered=p[7]&64; info.remoteWake=p[7]&32;
        info.maxMa=p[8]*(ss?8u:2u);
        unsigned pos=headerBytes;
        for (unsigned alt=0;alt<=(info.multiTt?1u:0u);++alt) {
            if (n-pos<16) return false;
            const uint8_t *i=p+pos, *e=i+9;
            // Linux accepts subclass 0/1. Some devices report interface
            // protocol zero even when the device descriptor declares TT.
            const unsigned protocol=alt?2:info.multiTt?1:deviceProtocol;
            if (i[0]!=9 || i[1]!=4 || i[2] || i[3]!=alt || i[4]!=1 || i[5]!=9 ||
                i[6]>1 || (i[7]!=protocol && (alt || i[7]))) return false;
            const unsigned packet=le16(e+4);
            if (e[0]!=7 || e[1]!=5 || (e[2]&0xf0)!=0x80 || !(e[2]&15) ||
                (e[3]!=3 && !(ss && e[3]==0x13)) || !packet || packet>1024 ||
                !e[6] || e[6]>16) return false;
            pos+=16;
            if (!alt) {
                info.endpoint=e[2];
                info.packet=packet;
                info.interval=e[6];
            }
            if (ss) {
                // Simple hub event bitmap, one packet, no streams/bursts.
                if (n-pos!=6 || p[pos]!=6 || p[pos+1]!=0x30 || p[pos+2] || p[pos+3] ||
                    !le16(p+pos+4) || le16(p+pos+4)>packet) return false;
                pos+=6;
            }
        }
        if (pos!=n) return false;
        out=info;
        return true;
    }
};
} // namespace nx_usb::xhci
