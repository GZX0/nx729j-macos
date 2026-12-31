// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NxHostPath.h"
#include "NxOtgSense.h"

namespace nx_otg {
// 27867a2, CC1/CC2, no PD supply. The PMIC reports Rd/open and no
// VBUS_DETECT in this state. Only compare the observed raw values here.
// Leave Status::data, VBUS, matchesAttachment and all routing gates alone.
// Each worker must independently pin the live USBIN and battery pair.
inline bool sourceContact(const nx_host_path::Evidence &before,
                               const nx_port_live::Status &cc,
                               const nx_host_path::Evidence &after,uint64_t now) {
    const auto &a=before.port;
    const auto &b=after.port;
    if (before.pending || after.pending || !nx_otg::settled(a,now) || !nx_otg::settled(b,now) ||
        !nx_otg::quiet(before.alt,before.pan) || !nx_otg::quiet(after.alt,after.pan) ||
        a.generation!=b.generation || a.sampled!=b.sampled || a.version!=b.version ||
        a.events.indications!=b.events.indications || a.events.lastGen!=b.events.lastGen ||
        a.events.lastStatus!=b.events.lastStatus || a.contract.bc!=b.contract.bc ||
        cc.raw.state!=2 || cc.failedApid>=0 || cc.failedPpid || cc.failedStatus ||
        !cc.directionMatches() || cc.src!=8 || cc.raw.misc!=(cc.pin11?0xcbu:0xc9u) ||
        nx_otg::contact(cc.contact(),b)!=nx_otg::Contact::NoDetect) return false;
    const auto same=[](const char *s,const char *expected) {
        if (!s) return false;
        while (*expected && *s==*expected) {++s; ++expected;}
        return *s==*expected;
    };
    return same(cc.dp,"inactive") && same(cc.vbus,"unknown") && same(cc.data,"unknown") &&
        same(cc.peer,"rd-open") && same(cc.power,"source") && same(cc.cc,cc.pin11?"cc2":"cc1");
}

} // namespace nx_otg
