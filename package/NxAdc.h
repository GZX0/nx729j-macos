// SPDX-License-Identifier: BSD-2-Clause-Patent
// PMK8550 SDAM pair, NX729J DTBO 14 fragment 8. Only status through
// the EE0 observer. No conversion, no channel, sample, latch or IRQ clear.
#pragma once
#include "NxUsbObserver.h"
#include "NxUsbSense.h"

namespace nx_adc {
constexpr unsigned revision=0x001, page0=0x090, page1=0x091;
constexpr unsigned pages[]={revision,page0,page1};
constexpr unsigned offsets[]={0x45,0xe5,0x46,0x48,0x49,0x4a};
static_assert(BR_APID_MAP+4*nx_usb::sense_detail::count<=0x3000 &&
              BR_CNFG_OWNER+4*nx_usb::sense_detail::count<=0x4000 &&
              BR_OBS_APID_STRIDE*nx_usb::sense_detail::count<=0x6000, "SPMI window");
struct Status {
    uint8_t hs=0, request=0, status=0, low=0, high=0, eoc=0;
    unsigned statusClass() const {
        // Keep all anomalous fields visible and never infer the channel
        // of a prior owner's EOC. Class bits can coexist.
        return unsigned(hs!=1 || request!=0) |
               (unsigned(bool(status&0x80))<<1) |
               (unsigned(low || high || eoc || (status&1))<<2) |
               (unsigned(bool(status&0x7e))<<3);
    }
    bool quiescent() const { return statusClass()==0; }
    void assign(const uint8_t *v) { *this={v[0],v[1],v[2],v[3],v[4],v[5]}; }
};
struct Snapshot {
    enum : int { Layout=-1, Mapping=-2, Timeout=-3, Denied=-4, Identity=-5,
                 Invalid=-6, Changed=-7, Busy=-8, Ok=2 };
    int state=Layout;
    unsigned page=0, reg=0;
    unsigned owner=0, subtype=0;
    Status bank[2]{};
    template<class Print> int format(char *buf,unsigned size,Print print) const {
        if (!buf || !size) return -1;
        const Status &a=bank[0],&b=bank[1];
        const int n=state==Ok ?
            print(buf,size,"ADC st=2 pmk=514a sdam=2e%02x owner=%x "
                  "bank0=%02x/%02x/%02x/%02x/%02x/%02x bank1=%02x/%02x/%02x/%02x/%02x/%02x "
                  "flags=%x/%x applied=0",subtype,owner,
                  unsigned(a.hs),unsigned(a.request),unsigned(a.status),unsigned(a.low),unsigned(a.high),unsigned(a.eoc),
                  unsigned(b.hs),unsigned(b.request),unsigned(b.status),unsigned(b.low),unsigned(b.high),unsigned(b.eoc),
                  a.statusClass(),b.statusClass()):
            print(buf,size,"ADC st=%d page=%03x reg=%02x applied=0",state,page,reg);
        if (n<=0 || unsigned(n)>=size) { buf[0]=0; return -1; }
        return n;
    }
};

// SM8550 PMIC arbiter v7. A unique EE0 writer is only a routing fact.
// A quiet SDAM and EE0 ownership are NOT an exclusive conversion lease.
template<class Read,class Available>
Snapshot sample(const br_arbiter &arb,Read read,Available available) {
    using S=Snapshot;
    using nx_usb::sense_detail::layout;
    using nx_usb::sense_detail::Channel;
    nx_usb::ObserverGuard guard;
    if (!guard.ready() || !available()) return {S::Busy};
    if (!layout(arb)) return {S::Layout};
    Channel routes[3]{};
    S result{},error{};
    for (unsigned i=0;i<3;++i) {
        auto &r=routes[i];
        if (!r.find(arb,pages[i]) || r.owner==UINT32_MAX) return {S::Mapping,pages[i]};
        for (unsigned j=0;j<i;++j) if (r.apid==routes[j].apid) return {S::Mapping,pages[i]};
        if ((r.owner&7)==0) result.owner|=1u<<i;
    }
    auto valid=[&]() {
        return layout(arb) && routes[0].valid(arb) && routes[1].valid(arb) && routes[2].valid(arb);
    };
    auto get=[&](unsigned page,unsigned off,uint8_t &value) {
        if (!available()) { error={S::Busy}; return false; }
        error={S::Changed,pages[page],off};
        if (!valid()) return false;
        const int rc=read(routes[page].apid,uint8_t(off),&value);
        if (rc) {
            if (rc==1) guard.poison();
            error.state=rc==1?S::Timeout:S::Denied;
            return false;
        }
        if (value==255) { error.state=S::Invalid; return false; }
        return valid();
    };
    auto identity=[&](unsigned i,bool first) {
        uint8_t type=0,sub=0;
        if (!get(i,4,type)) return false;
        if (type!=(i==0?0x51:0x2e)) {
            error={S::Identity,pages[i],4}; return false;
        }
        if (!get(i,5,sub)) return false;
        if (i==0 && sub!=0x4a) { error={S::Identity,pages[i],5}; return false; }
        if (first && i==1) result.subtype=sub;
        if (i && sub!=result.subtype) {
            error={first?S::Identity:S::Changed,pages[i],5}; return false;
        }
        return true;
    };
    for (unsigned i=0;i<3;++i) if (!identity(i,true)) return error;
    // qcom-spmi-adc5-gen3.ko checks HS == 1 and CONV_REQ == 0.
    // Bracket each observation with those predicates by reversing order.
    uint8_t observed[12]{};
    for (unsigned i=0;i<24;++i) {
        if (i==12) __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const unsigned at=i<12?i:23-i;
        uint8_t value=0;
        if (!get(1+at/6,offsets[at%6],value)) return error;
        if (i<12) observed[at]=value;
        else if (observed[at]!=value) return error;
    }
    for (unsigned i=3;i;--i) if (!identity(i-1,false)) return error;
    for (unsigned i=0;i<3;++i) {
        Channel other{};
        if (!valid() || !other.find(arb,pages[i]) || routes[i].apid!=other.apid ||
            other.map!=routes[i].map || other.owner!=routes[i].owner || !valid())
            return {S::Changed,pages[i]};
    }
    if (!available()) return {S::Busy};
    result.bank[0].assign(observed);
    result.bank[1].assign(observed+6);
    result.state=S::Ok;
    return result;
}
} // namespace nx_adc
