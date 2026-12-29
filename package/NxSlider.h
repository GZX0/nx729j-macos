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
    // Retry count belongs to the queued target. A new OS request starts
    // with its own budget even if it replaces a deferred target in place.
    struct Pending {
        uint32_t epoch;
        unsigned target, retries;
        unsigned goal(uint32_t active) const { return epoch==active ? target : 0; }
    };
    uint64_t word=0;
    uint32_t serial=0;
    static constexpr uint32_t staging=1u<<31;
    // Reserve the slot before reading the display epoch. A concurrent
    // wake, cancel or new slider request supersedes the reservation.
    // The worker must not consume it before the producer arms its timer.
    uint64_t begin() {
        const uint64_t ticket=__atomic_add_fetch(&serial,1u,__ATOMIC_RELAXED);
        const uint64_t marker=(ticket<<32)|staging;
        __atomic_store_n(&word,marker,__ATOMIC_RELEASE);
        return marker;
    }
    bool finish(uint64_t marker, unsigned logical, uint32_t epoch) {
        const uint64_t target=level(logical);
        const uint64_t value=target ? (uint64_t(epoch)<<32)|target : UINT64_MAX;
        return uint32_t(marker)==staging && __atomic_compare_exchange_n(
            &word,&marker,value,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    }
    void submit(unsigned logical, uint32_t epoch) {
        const uint64_t target=level(logical);
        // A cancellation during a transaction must also block its resume.
        __atomic_store_n(&word,target ? (uint64_t(epoch)<<32)|target : UINT64_MAX,__ATOMIC_RELEASE);
    }
    Pending drain() {
        uint64_t w=__atomic_load_n(&word,__ATOMIC_ACQUIRE);
        if (!w || uint32_t(w)==staging ||
            !__atomic_compare_exchange_n(&word,&w,0,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) ||
            w==UINT64_MAX) return {};
        return {uint32_t(w>>32),unsigned(w&0xffffu),unsigned(w>>16)&3u};
    }
    bool pending() const { return __atomic_load_n(&word,__ATOMIC_ACQUIRE)!=0; }
    bool resume(unsigned target, uint32_t epoch, unsigned retries=0) {
        uint64_t empty=0;
        const uint64_t next=(uint64_t(epoch)<<32)|(uint64_t(retries)<<16)|target;
        return retries<=3 && scale(target) && __atomic_compare_exchange_n(&word,&empty,
               next,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    }
};
}
