// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J DTBO 14. The two SAR controllers share L9B. This is not the
// 3.3 V fingerprint supply configuration used by the tablet.
#pragma once
#include <stdint.h>
namespace nx_trigger {
struct Rail {
    enum State : unsigned { Missing, Busy, Layout, Channel, Identity, Denied, TimedOut,
                            Changed, Invalid, Off, Mismatch, Range, Ready };
    State state=Missing;
    unsigned subtype=0, status=0, enable=0, requested=0, applied=0;
    // PM8550 ldo9 is a PLDO, not an NLDO or a vibrator channel.
    static constexpr bool pldo(unsigned sub) {
        return (sub>=99 && sub<=102) || (sub>=122 && sub<=125) ||
               (sub>=144 && sub<=147) || sub==179;
    }
    bool same(const Rail &o) const {
        return subtype==o.subtype && status==o.status && enable==o.enable &&
               requested==o.requested && applied==o.applied;
    }
    bool live() const {
        return state==Ready && pldo(subtype) && status<=255 && (status&0xe0)==0x80 &&
               enable==0x80 && requested==applied && !(applied&7) &&
               applied>=2960 && applied<=3008;
    }
};
} // namespace nx_trigger
extern "C" int nx_trigger_rail(nx_trigger::Rail *,bool (*)());
