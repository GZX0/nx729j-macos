// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB 2.0 / 3.x chapters 9 & 11. HubConfig works in the Addressed state.
// HubDetails is meaningful only after a separately authorized configuration.
// See Linux 6.18.66 drivers/usb/core/{config,hub}.c and uapi/linux/usb/ch11.h.
#pragma once
#include <stdint.h>

namespace nx_usb::xhci {
struct HubConfig {
    // One hub interface. HS hubs can present a second setting for multi-TT.
    // SS interrupt IN has a mandatory companion. No opaque vendor records.
    static constexpr unsigned headerBytes=9, maxBytes=9+2*(9+7);
    unsigned number=0, protocol=0, endpoint=0, packet=0, interval=0, maxMa=0, payload=0;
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
                info.payload=packet;
                info.interval=e[6];
            }
            if (ss) {
                // Simple hub event bitmap, one packet, no streams/bursts.
                if (n-pos!=6 || p[pos]!=6 || p[pos+1]!=0x30 || p[pos+2] || p[pos+3] ||
                    !le16(p+pos+4) || le16(p+pos+4)>packet) return false;
                info.payload=le16(p+pos+4);
                pos+=6;
            }
        }
        if (pos!=n) return false;
        out=info;
        return true;
    }
};

struct HubDetails {
    enum class Control : uint8_t { Ganged, Individual, Absent };
    static constexpr unsigned maxPorts=31, maxBytes=15;
    unsigned ports=0, powerGoodMs=0, controllerMa=0, ttBits=0;
    unsigned headerNs=0, delayNs=0, pathNs=0;
    bool compound=false, indicators=false;
    Control power=Control::Absent, protection=Control::Absent;
    // Preserve USB's 1-based port numbers. Exclude the hub bit and padding.
    uint32_t fixed=0, powered=0, connected=0, enabled=0, changed=0;
    static unsigned size(const uint8_t *p,unsigned n,unsigned speed) {
        if (!p || n<3 || !p[2] || !((speed==3 && p[1]==0x29 && p[2]<=maxPorts) ||
            ((speed==4 || speed==5) && p[1]==0x2a && p[2]<=15))) return 0;
        const unsigned bytes=speed==3 ? 7+2*(1+p[2]/8) : 12;
        return p[0]==bytes ? bytes : 0;
    }
    static bool parse(const uint8_t *p,unsigned n,unsigned speed,const HubConfig &cfg,HubDetails &out) {
        out={};
        if (!n || n!=size(p,n,speed) || !cfg.number || cfg.payload>cfg.packet ||
            cfg.payload<1u+p[2]/8u || (speed==3 ? cfg.protocol>2 : cfg.protocol!=3)) return false;
        const bool ss=speed!=3;
        const unsigned flags=HubConfig::le16(p+3);
        if (flags & (ss ? 0xffe0 : 0xff00)) return false;
        HubDetails h{};
        h.ports=p[2]; h.compound=flags&4; h.indicators=flags&128;
        h.power=(flags&2)?Control::Absent:(flags&1)?Control::Individual:Control::Ganged;
        h.protection=(flags&16)?Control::Absent:(flags&8)?Control::Individual:Control::Ganged;
        h.powerGoodMs=2u*p[5];
        h.controllerMa=p[6];
        if (ss) {
            h.headerNs=100u*p[7];
            h.delayNs=HubConfig::le16(p+8);
            // Only a directly attached hub. No upstream hub delay.
            h.pathNs=h.delayNs>65535-40 ? 65535 : h.delayNs+40;
        } else if (cfg.protocol) h.ttBits=8u*(1u+((flags>>5)&3));
        const unsigned map=ss?10:7;
        for (unsigned port=1;port<=h.ports;++port)
            if (p[map+port/8]&(1u<<(port&7))) h.fixed|=1u<<port;
        out=h;
        return true;
    }
    // USB2 power is bit 8. For SS it moves to bit 9 and bit 8 is
    // part of the link state. Never interpret a change as a fresh plug.
    enum class State { Ok, Fault, Invalid };
    State port(unsigned id,unsigned speed,uint32_t raw) {
        if (!id || id>ports || id>maxPorts || (speed!=3 && speed!=4 && speed!=5))
            return State::Invalid;
        // A new reading replaces this port only. In particular a detached
        // socket, malformed response or fault cannot leave a stale bit set.
        const uint32_t bit=1u<<id;
        powered&=~bit; connected&=~bit; enabled&=~bit; changed&=~bit;
        const unsigned status=raw&65535, change=raw>>16;
        if ((status|change)&8) return State::Fault;
        if ((status&(speed==3?0xe0c0:0xe004)) || (change&(speed==3?0xffc0:0xff04)) ||
            (speed==3 && (status&0x600)==0x600) || ((status&3)==2)) return State::Invalid;
        if (status&(speed==3?0x100:0x200)) powered|=bit;
        if (status&1) connected|=bit;
        if (status&2) enabled|=bit;
        if (change) changed|=bit;
        return State::Ok;
    }
};
} // namespace nx_usb::xhci
