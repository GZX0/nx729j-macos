// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J. The OS slider uses the existing service's logical scale. These
// are not measured nits. Linux's RM692H0 default is 1024, our boot DBV is
// 2048. Never select HBM, write zero or go above the observed boot value.
#pragma once
#include <stdint.h>

namespace nx_slider {
constexpr unsigned low=1024, high=2048, step=128;
constexpr unsigned first=100, last=2047;
constexpr unsigned level(unsigned logical) {
    if (!logical || logical>last) return 0;
    if (logical<=first) return low;
    return low+((logical-first)*(high-low)+(last-first)/2)/(last-first);
}
constexpr unsigned scale(unsigned actual) {
    if (actual<low || actual>high) return 0;
    return first+((actual-low)*(last-first)+(high-low)/2)/(high-low);
}
constexpr unsigned next(unsigned actual, unsigned goal) {
    if (!scale(actual) || !scale(goal)) return 0;
    return actual+step<goal ? actual+step : goal+step<actual ? actual-step : goal;
}

// A request belongs to one continuous display-on interval. Holding the
// epoch alongside the DBV prevents a queued fade from crossing a blank.
struct Mailbox {
    uint64_t word=0;
    void submit(unsigned logical, uint32_t epoch) {
        const uint64_t target=level(logical);
        // A cancellation during a transaction must also block its resume.
        __atomic_store_n(&word,target ? (uint64_t(epoch)<<32)|target : UINT64_MAX,__ATOMIC_RELEASE);
    }
    unsigned take(uint32_t epoch) {
        const uint64_t w=__atomic_exchange_n(&word,0,__ATOMIC_ACQ_REL);
        return w!=UINT64_MAX && (w>>32)==epoch ? unsigned(w) : 0;
    }
    bool resume(unsigned target, uint32_t epoch) {
        uint64_t empty=0;
        return scale(target) && __atomic_compare_exchange_n(&word,&empty,
               (uint64_t(epoch)<<32)|target,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    }
};
}
