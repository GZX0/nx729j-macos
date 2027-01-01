// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8550 (Humu), SID 1, PID c9. Active/valid selectors are mV, not
// measurements. Only the EE0 observer, no RPMh or write channel.
#pragma once
#include "NxTriggerRail.h"
#include "NxUsbObserver.h"
#include "NxUsbSense.h"
namespace nx_trigger {
template<class Read,class Awake>
[[nodiscard]] Rail observe(const br_arbiter &a,Read read,Awake awake) {
    using namespace nx_usb::sense_detail;
    using R=Rail;
    nx_usb::ObserverGuard guard;
    if (!guard.ready() || !awake()) return {R::Busy};
    if (!layout(a)) return {R::Layout};
    constexpr unsigned ppid[]={0x101,0x1c9};
    Channel ch[2]{};
    for (unsigned i=0;i<2;++i)
        if (!ch[i].find(a,ppid[i]) || ch[i].owner==UINT32_MAX) return {R::Channel};
    if (ch[0].apid==ch[1].apid) return {R::Channel};
    const auto stable=[&] {
        return awake() && layout(a) && ch[0].valid(a) && ch[1].valid(a) && guard.ready();
    };
    auto byte=[&](unsigned i,unsigned reg,uint8_t &v) {
        if (!stable()) return R::Changed;
        const int rc=read(ch[i].apid,uint8_t(reg),&v);
        if (rc==1) { guard.poison(); return R::TimedOut; }
        if (rc) return R::Denied;
        if (!stable()) return R::Changed;
        return v==255?R::Invalid:R::Missing;
    };
    R first{};
    // Bracket status and both selectors with the peripheral identity.
    // Reverse byte order on the second pass so a torn update cannot
    // produce a stable voltage by reusing a previously read byte.
    for (unsigned pass=0;pass<2;++pass) {
        constexpr uint8_t fields[]={4,5,4,5,8,0x46,0x40,0x41,0x42,0x43,0x46,8,5,4,5,4};
        uint8_t v[sizeof fields]{};
        for (unsigned n=0;n<sizeof fields;++n) {
            const unsigned at=pass?sizeof fields-1-n:n;
            if (const auto rc=byte(n<2 || n>=14?0:1,fields[at],v[at])) return {rc};
            if (n==1 && (v[pass?15:0]!=0x51 || v[pass?14:1]!=0x49)) return {R::Identity};
            if (n==3 && (v[pass?13:2]!=4 || !R::pldo(v[pass?12:3]))) return {R::Identity};
        }
        for (unsigned i=0;i<6;++i) if (v[i]!=v[15-i]) return {R::Changed};
        R next{R::Missing,v[3],v[4],v[5],unsigned(v[6])|(unsigned(v[7])<<8),
               unsigned(v[8])|(unsigned(v[9])<<8)};
        if (pass && !first.same(next)) return {R::Changed};
        first=next;
    }
    for (unsigned i=0;i<2;++i) {
        Channel end{};
        if (!stable() || !end.find(a,ppid[i]) || end.apid!=ch[i].apid ||
            end.owner!=ch[i].owner || end.map!=ch[i].map || !stable()) return {R::Changed};
    }
    if ((first.status&0x60) || (first.enable&~128u) || ((first.status^first.enable)&128))
        first.state=R::Invalid;
    else if (!first.enable) first.state=R::Off;
    else if (first.requested!=first.applied) first.state=R::Mismatch;
    else {
        first.state=R::Ready;
        if (!first.live()) first.state=R::Range;
    }
    return first;
}
} // namespace nx_trigger
