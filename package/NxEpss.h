// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read only. SM8550 cpufreq@17d91000, Linux 6.18.66 epss_soc_data.
// The EPSS state (LMh feedback) and the requested LUT levels answer
// different questions. Neither is a cycle counter or a power reading.
#pragma once
#include <stdint.h>

namespace nx_epss {
constexpr uint64_t start=0x17d91000;
constexpr unsigned span=0x330, entries=40;
constexpr unsigned cores[]={3,4,1};
constexpr unsigned khz(uint32_t row) { return row>>30 ? (row&255)*19200u : 300000u; }
enum State : unsigned { Missing, Off, Changed, Ready };
struct Domain {
    State status=Missing;
    unsigned levels=0,requests=0,first=0,last=0,lo=0,hi=0,max=0;
    const char *name() const {
        return status==Ready ? "ok" : status==Changed ? "moving" : status==Off ? "off" : "na";
    }
};
// read() is a guarded, volatile load from a single read-only window.
// Never read interrupt status, voltage LUT, L3 votes or reset registers.
template<class Read>
Domain inspect(unsigned d,Read read) {
    if (d>=3) return {};
    Domain out{};
    uint32_t enabled=0,config=0,state=0,end=0,tmp=0;
    const auto take=[&](unsigned off,uint32_t &value) {
        return !(off&3) && off<span && read(off,value) && value!=UINT32_MAX;
    };
    if (!take(0,enabled)) return {};
    if (!(enabled&1)) {
        if (take(0,tmp) && tmp==enabled) out.status=Off;
        return out;
    }
    if (!take(0xb0,config) || !take(0x20,state)) return {};
    out.requests=config&1 ? cores[d] : 1;
    unsigned votes[4]={};
    for (unsigned i=0;i<out.requests;++i)
        if (!take(0x320+4*i,votes[i]) || votes[i]>=entries) return {};
    uint32_t table[entries]={};
    unsigned used=0;
    for (unsigned i=0;i<entries;++i) {
        if (!take(0x100+4*i,table[i])) return {};
        ++used;
        const unsigned f=khz(table[i]);
        if (!f || f<out.max || f>4000000) return {};
        if (f==out.max) break; // first repeated frequency terminates the LUT
        out.max=f;
        ++out.levels;
    }
    if (out.levels<2) return {};
    // Two passes include the terminator. Do not combine a vote with a
    // changed table. A changing domain feedback value itself is normal.
    for (unsigned i=used;i;--i)
        if (!take(0x100+4*(i-1),tmp) || tmp!=table[i-1]) return {};
    bool moved=false;
    for (unsigned i=0;i<out.requests;++i) {
        if (!take(0x320+4*i,tmp) || tmp>=out.levels || votes[i]>=out.levels) return {};
        if (tmp!=votes[i]) moved=true;
        const unsigned f=khz(table[tmp]);
        if (!out.lo || f<out.lo) out.lo=f;
        if (f>out.hi) out.hi=f;
    }
    if (!take(0x20,end) || !take(0xb0,tmp) || tmp!=config || !take(0,tmp) || tmp!=enabled) return {};
    out.first=(state&255)*19200u;
    out.last=(end&255)*19200u;
    if (out.first>4000000 || out.last>4000000) return {};
    if (moved) {
        out.lo=out.hi=0;
        out.status=Changed;
    } else out.status=Ready;
    return out;
}
} // namespace nx_epss
