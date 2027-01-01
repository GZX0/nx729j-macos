// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 warm, read-only QMP/PIPE handoff. A plain USB PD dock may
// produce no PAN at all. In that case there is NO protocol Route. Only
// the already-running, locked USB-only PHY can supply lane evidence.
// Never changes a clock, QMP setting, VBUS, DP or an orientation pin.
#pragma once
#include "NxHostPath.h"

namespace nx_pipe {
using Evidence=nx_host_path::Evidence;
struct Signature {
    uint32_t gen=0, status=0, indications=0, notices=0, serial=0, rdo=0;
    uint64_t sampled=0, received=0;
    unsigned bc=0, orientation=0;
    static Signature from(const Evidence &e) {
        return {e.port.generation,e.port.status,e.port.events.indications,e.pan.notices,
                e.alt.events,e.port.contract.rdo,e.port.sampled,e.alt.received,
                e.port.contract.bc,e.alt.orientation};
    }
    bool same(const Signature &old) const {
        return status==old.status && indications==old.indications && notices==old.notices &&
               serial==old.serial && rdo==old.rdo && received==old.received && bc==old.bc &&
               orientation==old.orientation;
    }
    bool follows(const Signature &old,uint64_t now) const {
        return old.gen && gen && old.gen==gen-1 && same(old) && old.sampled && old.sampled<sampled &&
               sampled<=now && now-old.sampled<30000;
    }
};

template<class Status>
bool contact(const Evidence &a,const Status &cc,const Evidence &b,uint64_t now) {
    // A mux notification alone cannot grant the PHY. Do not accept a
    // withdrawn, stale or DP assignment, even when HPD reads low.
    return port(a.alt,a.pan,a.port,now) && port(b.alt,b.pan,b.port,now) &&
        Signature::from(a).same(Signature::from(b)) &&
        nx_host_path::assess(a,cc,b,now).usb2 &&
        (cc.raw.misc==0xa9 || cc.raw.misc==0xab) && cc.pin11==int((cc.raw.misc>>1)&1) &&
        cc.contact().matchesAttachment(b.port.generation,b.port.status,cc.pin11!=0);
}

constexpr uint32_t base=0x088e8000;
struct Failure {
    unsigned pa=0, value=0;
};
// GCC and TCSR are outside the QMP aperture. Verify those first to
// avoid touching a collapsed PHY. The separate HS PHY BCR may toggle
// while D+/D- are being prepared. Never admit a reset of the combo PHY.
template<class Read>
bool warm(Read read,bool reverse,Failure &failed) {
    const auto match=[&](uint32_t pa,uint32_t mask,uint32_t want) {
        uint32_t word=UINT32_MAX;
        if (read(pa,word) && word!=UINT32_MAX && (word&mask)==want) return true;
        failed={pa,word};
        return false;
    };
    const auto gates=[&]() {
        return match(0x139008,0x18000,0x10000) && match(0x15001c,0x18000,0x10000) &&
               match(0x139000,1,0) && match(0x150000,1,0) && match(0x150008,1,0) &&
               match(0x1fd5108,1,1) && match(0x1fd5118,1,1) &&
               match(0x139060,0x80000001,1) && match(0x139064,0x80000001,1) &&
               match(0x139068,0x80000001,1) && match(0x13906c,3,0);
    };
    // NX729J A17 offsets checked by nx729j-io-wiring.py. Only accept
    // explicit software orientation with the USB lanes released. DP
    // reset may be held or both clients released in USB-only mode.
    const auto combo=[&]() {
        uint32_t hold=UINT32_MAX;
        if (!read(base+0x1c,hold) || hold==UINT32_MAX || ((hold&15)!=0 && (hold&15)!=3)) {
            failed={base+0x1c,hold};
            return false;
        }
        return match(base+8,1,1) && match(base+4,1,0) && match(base+0xc,3,0) &&
               match(base,3,1) && match(base+0x10,3,reverse?3:2) &&
               match(base+0x1c,15,hold&15) && match(base+0x1c40,1,1) &&
               match(base+0x1c00,1,0) && match(base+0x1c44,3,3) &&
               match(base+0x1c14,64,0);
    };
    return gates() && combo() && gates();
}
} // namespace nx_pipe
