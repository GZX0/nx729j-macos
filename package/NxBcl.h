// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 DTBO 14: both IBAT thermal sensors use the SID 7 BCL.
// Vendor bcl_pmic5.ko bcl_probe, bcl_read_ibat, bcl_read_vbat_tz.
// Only observe a monitor already enabled by firmware. Neither the monitor
// codes nor their sign establish pack voltage, charging state or capacity.
#pragma once
#include "NxUsbObserver.h"
#include "NxUsbSense.h"

namespace nx_bcl {
constexpr unsigned revision=nx_usb::sense_detail::revision, page=0x747;
// BOOT.MXF.2.5.1@c60ac2f1 hw_module_type.h: FG=13, FG_BCL=18.
// Only this legacy identity is eligible for monitor data.
constexpr unsigned kind=0x0d12, enable=0x46, voltage=0x76, current=0x86;
// PM8550B 51/47, PPID 747. The DT identifies a BCL v5 here but the
// peripheral does not match FG_BCL. Only the full 7736e9d board signature
// can qualify for reading MONITOR_EN. Never read samples on this path.
constexpr unsigned boardMetadata=0x0902;
constexpr int currentMa(uint8_t major,uint8_t code) {
    // Neither BCL node overrides the gain, uses CCM or selects QG 5A.
    // Signed division truncates towards zero, as in the vendor module.
    const int value = code < 128 ? int(code) : int(code)-256;
    return value*(major>=4?93753:78127)/1000;
}
constexpr int voltageMv(uint8_t code) { return int(code)*49827/1000; }

struct Snapshot {
    enum : int { Layout=-1, Mapping=-2, Timeout=-3, Denied=-4, Identity=-5,
                 Invalid=-6, Changed=-7, Busy=-8, Off=1, On=2 };
    int state=Layout;
    unsigned at=0, reg=0, observed=0;
    uint8_t major=0, minor=0, ctl=0, cap=0;
    uint8_t v[2]={}, i[2]={};
    // Kept separate so diagnostics never imply a usable monitor.
    uint8_t idMajor=0, idMinor=0, param1=0, param2=0;
    int8_t monitorEn=-1;
    bool boardSignature() const {
        return state==Identity && at==page && reg==4 && observed==boardMetadata &&
               idMajor==4 && idMinor==2 && param1==0x47 && param2==0;
    }
    bool hasVoltage() const { return major>=4 ? (cap&1u)!=0 : cap!=0; }
    bool validV() const {
        return state==On && hasVoltage() && v[0] && v[0]<0x7f && v[0]==v[1];
    }
    bool validI() const {
        // A zero causes the vendor reader to reuse an old value. Reject
        // all ones too, even though it can also encode a small current.
        return state==On && i[0] && i[0]!=255 && i[0]==i[1];
    }
    template<class Print> int format(char *text,unsigned size,Print print) const {
        if (!text || !size) return -1;
        int n;
        if (state==On) {
            char mv[12]="na",ma[12]="na";
            if (validV()) print(mv,sizeof mv,"%d",voltageMv(v[0]));
            if (validI()) print(ma,sizeof ma,"%d",currentMa(major,i[0]));
            n=print(text,size,"BCL st=2 rev=%02x/%02x ctl=%02x cap=%02x v=%02x/%02x i=%02x/%02x "
                    "mon_mv=%s mon_ma=%s applied=0",unsigned(major),unsigned(minor),unsigned(ctl),
                    unsigned(cap),unsigned(v[0]),unsigned(v[1]),unsigned(i[0]),unsigned(i[1]),mv,ma);
        } else if (state==Off) {
            n=print(text,size,"BCL st=1 rev=%02x/%02x ctl=%02x applied=0",
                    unsigned(major),unsigned(minor),unsigned(ctl));
        } else if (state==Identity && at==page && observed==boardMetadata && idMajor) {
            char params[6]="na";
            if (idMajor>=4) print(params,sizeof params,"%02x/%02x",unsigned(param1),unsigned(param2));
            const char *monitor="";
            if (boardSignature() && (monitorEn==0 || monitorEn==1))
                monitor=monitorEn ? " monitor_en=1" : " monitor_en=0";
            n=print(text,size,"BCL st=-5 page=%03x reg=04 observed=%04x rev=%02x/%02x param=%s%s applied=0",
                    at,observed,unsigned(idMajor),unsigned(idMinor),params,monitor);
        } else if (state==Identity && at==page && observed) {
            n=print(text,size,"BCL st=-5 page=%03x reg=%02x observed=%04x applied=0",at,reg,observed);
        } else {
            n=print(text,size,"BCL st=%d page=%03x reg=%02x applied=0",state,at,reg);
        }
        if (n<=0 || unsigned(n)>=size) { text[0]=0; return -1; }
        return n;
    }
};

template<class Read,class Available>
Snapshot sample(const br_arbiter &arb,Read read,Available available) {
    using S=Snapshot;
    using nx_usb::sense_detail::Channel;
    using nx_usb::sense_detail::layout;
    nx_usb::ObserverGuard guard;
    if (!guard.ready() || !available()) return {S::Busy};
    if (!layout(arb)) return {S::Layout};
    constexpr unsigned pages[]={revision,page};
    Channel route[2]{};
    for (unsigned j=0;j<2;++j)
        if (!route[j].find(arb,pages[j]) || route[j].owner==UINT32_MAX ||
            (j && route[0].apid==route[1].apid)) return {S::Mapping,pages[j]};
    S result{},error{};
    auto valid=[&]() { return layout(arb) && route[0].valid(arb) && route[1].valid(arb); };
    auto finish=[&](S snapshot) -> S {
        for (unsigned j=0;j<2;++j) {
            Channel end{};
            if (!valid() || !end.find(arb,pages[j]) || end.apid!=route[j].apid ||
                end.map!=route[j].map || end.owner!=route[j].owner || !valid()) return {S::Changed,pages[j]};
        }
        if (!available()) return {S::Busy};
        return snapshot;
    };
    auto get=[&](unsigned idx,unsigned off,uint8_t &out) {
        if (!available()) { error={S::Busy}; return false; }
        error={S::Changed,pages[idx],off};
        if (!valid()) return false;
        const int rc=read(route[idx].apid,uint8_t(off),&out);
        if (rc) {
            if (rc==1) guard.poison();
            error.state=rc==1?S::Timeout:S::Denied;
            return false;
        }
        return valid();
    };
    auto identity=[&](unsigned idx) {
        const unsigned id=idx?kind:nx_usb::sense_detail::model;
        for (unsigned offset=4;offset<=5;++offset) {
            uint8_t value=0;
            if (!get(idx,offset,value)) return false;
            if (value!=((id>>(offset==4?8:0))&255u)) { error.state=S::Identity; return false; }
        }
        return true;
    };
    auto stable=[&](unsigned off,uint8_t &field,bool first) {
        uint8_t value=0;
        if (!get(1,off,value)) return false;
        if (value==255 || (off==1 && !value)) { error.state=S::Invalid; return false; }
        if (!first && field!=value) return false;
        field=value;
        return true;
    };
    // The older FG_BCL enum need not describe the peripheral on this board.
    // Report a rejected pair only on entry, after a second sample in reverse
    // order and a closing PMIC check. Unknown pairs stop at the identity.
    uint8_t type=0,subtype=0;
    if (!identity(0) || !get(1,4,type)) return error;
    if (!type || type==255) return {S::Identity,page,4};
    if (!get(1,5,subtype)) return error;
    const unsigned observed=(unsigned(type)<<8)|subtype;
    if (observed!=kind) {
        const unsigned offset=type==(kind>>8)?5:4;
        if (!subtype || subtype==255) return {S::Identity,page,offset};
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        uint8_t again=0;
        if (!get(1,5,again) || again!=subtype || !get(1,4,again) || again!=type) return error;
        S meta{S::Identity,page,offset,observed};
        if (observed==boardMetadata) {
            if (!stable(1,meta.idMajor,true) || !stable(0,meta.idMinor,true)) return error;
            const bool params=meta.idMajor>=4;
            if (params && (!stable(0x0e,meta.param1,true) || !stable(0x0f,meta.param2,true))) return error;
            auto confirm=[&]() -> S {
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (params && (!stable(0x0f,meta.param2,false) || !stable(0x0e,meta.param1,false))) return error;
                if (!stable(0,meta.idMinor,false) || !stable(1,meta.idMajor,false) ||
                    !get(1,4,again) || again!=type || !get(1,5,again) || again!=subtype ||
                    !identity(0)) return error;
                return finish(meta);
            };
            const S checked=confirm();
            if (!checked.boardSignature()) return checked;
            // Require the complete PMIC and peripheral signature around
            // both reads and recheck APID uniqueness between them too.
            uint8_t control=0;
            if (!stable(enable,control,true)) return error;
            const S between=finish(meta);
            if (!between.boardSignature()) return between;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if (!stable(enable,control,false)) return error;
            meta.monitorEn=int8_t(control>>7);
            return confirm();
        }
        if (!identity(0)) return error;
        return finish(meta);
    }
    if (!stable(1,result.major,true) || !stable(0,result.minor,true) ||
        !stable(enable,result.ctl,true)) return error;
    if (result.ctl&0x80) {
        // From major 4 the voltage capability is bit 0 of +0x0e.
        // Older BCL versions require a non-zero +0x72 instead.
        const unsigned feature=result.major>=4?0x0e:0x72;
        if (!stable(feature,result.cap,true)) return error;
        if (result.hasVoltage() && !get(1,voltage,result.v[0])) return error;
        if (!get(1,current,result.i[0])) return error;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (!get(1,current,result.i[1])) return error;
        if (result.hasVoltage() && !get(1,voltage,result.v[1])) return error;
        if (!stable(feature,result.cap,false)) return error;
        result.state=S::On;
    } else result.state=S::Off;
    if (!stable(enable,result.ctl,false) || !stable(0,result.minor,false) ||
        !stable(1,result.major,false) || !identity(1) || !identity(0)) return error;
    return finish(result);
}
} // namespace nx_bcl
