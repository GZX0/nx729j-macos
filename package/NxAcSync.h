// SPDX-License-Identifier: BSD-2-Clause-Patent
// Explicit, finite AC updates for the NX729J daily (ADSP-off) profile.
// Serialized by nx_hw_busy. No user-supplied power value or charge request.
#pragma once
#include "NxScpq.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

namespace nx_ac {
struct Sync {
    // XNU has no "unknown" AC notification. Retain the last successful
    // event for edge suppression, never convert a sampling gap to unplug.
    int sent=-1, pending=-1;
    bool confirmed=false;
    uint64_t last=0;
    static constexpr uint64_t minimumMs=750, expiryMs=nx_scpq::InputCache::lifetimeMs;
    int cached(uint64_t now) const {
        return confirmed && now>=last && now-last<expiryMs ? sent : -1;
    }
    static int path(const nx_scpq::Supply &s) {
        // Only a disabled boost converter can supply a result in this
        // profile. Reject fault, suspended and unclassified USB states.
        if (s.source.state!=nx_scpq::Snapshot::Ok || s.boost || (s.source.usb&0xe0) ||
            (s.source.chgr&0x78)) return -1;
        return s.source.external();
    }
    template<class Clock, class Read, class Notify>
    int update(Clock clock, Read read, Notify notify) {
        const uint64_t start=clock();
        if (pending>=0 && start>=last && start-last<minimumMs) return -EBUSY;
        const int previous=pending;
        pending=-1;
        confirmed=false;
        nx_scpq::Supply sample{};
        const int rc=read(sample);
        if (rc) return rc;
        const uint64_t now=clock();
        const int input=path(sample);
        if (input<0 || now<start || now-start>=minimumMs) return -EIO;
        const bool agree=previous==input && start>=last && now-last<expiryMs;
        last=now;
        if (agree && input!=sent) {
            const int error=notify(input);
            if (error) return error;
            sent=input;
        }
        pending=input;
        confirmed=agree;
        return 0;
    }
};
} // namespace nx_ac
