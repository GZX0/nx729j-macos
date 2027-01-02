// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once in WifiProbe.cpp next to the existing shared EE0 accessors.
// ThermalProbe supplies the board and awake checks. Only the requested
// observation runs. This path never programs a peripheral.
#include "NxUsbSharedRails.h"
#include "NxTriggerSupply.h"
template<class Sample>
static int nx_monitor_call(bool (*awake)(void),Sample sample) {
    if (!awake) return -EINVAL;
    const auto ready=[&]() {
        return awake() && __atomic_load_n(&nxWcnStackStarted,__ATOMIC_ACQUIRE) &&
               nx_wcn_dma::ready() && nx_touch_supply_ready();
    };
    if (!ready()) return -EBUSY;
    Window core{},config{},observer{};
    constexpr IOOptionBits ro=kIOMapInhibitCache|kIOMapReadOnly;
    auto mapped=[&](Window &w,uint64_t pa,unsigned bytes,IOOptionBits mode) {
        return ready() && mapWindow(w,pa,bytes,mode) && nx_usb::covers(w,bytes) && ready();
    };
    int rc=-EIO;
    // The only writable aperture is the observer's EXT_READL command port.
    // Never map a PMIC write channel or invoke the tablet ADC driver.
    if (mapped(core,kSpmiCore,0x3000,ro) && mapped(config,kSpmiCnfg,0x4000,ro) &&
        mapped(observer,kSpmiObs,0x6000,kIOMapInhibitCache)) {
        const br_arbiter arb{core.va,config.va,0};
        rc=sample(arb,[&](int apid,uint8_t reg,uint8_t *value,uint32_t *failure=nullptr) {
            if (failure) return br_read8_status(observer.va,&arb,apid,reg,value,failure);
            return br_read8(observer.va,&arb,apid,reg,value);
        },ready);
    }
    release(observer);
    release(config);
    release(core);
    return ready() ? rc : -EBUSY;
}
// The QUP worker supplies its own live admission predicate. The
// trigger request never runs as part of a USB, fan or ADC sample.
extern "C" int nx_trigger_rail(nx_trigger::Rail *out,bool (*awake)()) {
    if (!out) return -EINVAL;
    using R=nx_trigger::Rail;
    *out={};
    if (!awake) return -EINVAL;
    R observed{};
    const int rc=nx_monitor_call(awake,[&](const br_arbiter &arb,auto read,auto ready) {
        observed=nx_trigger::observe(arb,read,ready);
        return ready()?0:-EBUSY;
    });
    if (!rc) *out=observed;
    return rc;
}

template<class Sample>
static int nx_monitor_observe(char *text,unsigned size,bool (*awake)(void),Sample sample) {
    if (!text || size<2) return -EINVAL;
    text[0]=0;
    const int rc=nx_monitor_call(awake,[&](const br_arbiter &arb,auto read,auto ready) {
        const int n=sample(arb,read,ready).format(text,size,snprintf);
        return n<0 ? -EOVERFLOW : n;
    });
    if (rc<0) text[0]=0;
    return rc;
}
extern "C" int nx_adc_observe(char *text,unsigned size,bool (*awake)(void)) {
    return nx_monitor_observe(text,size,awake,[](const br_arbiter &arb,auto read,auto ready) {
        return nx_adc::sample(arb,read,ready);
    });
}
extern "C" int nx_bcl_observe(char *text,unsigned size,bool (*awake)(void)) {
    return nx_monitor_observe(text,size,awake,[](const br_arbiter &arb,auto read,auto ready) {
        return nx_bcl::sample(arb,read,ready);
    });
}
extern "C" int nx_alarm_observe(char *text,unsigned size,bool (*awake)(void)) {
    return nx_monitor_observe(text,size,awake,[](const br_arbiter &arb,auto read,auto ready) {
        return nx_alarm::sample<true>(arb,read,ready);
    });
}
extern "C" int nx_supply_observe(char *text,unsigned size,bool (*awake)(void)) {
    return nx_monitor_observe(text,size,awake,[](const br_arbiter &arb,auto read,auto ready) {
        return nx_scpq::supply(arb,read,ready);
    });
}
static int nx_shared_rails_observe(char *text,unsigned size,bool (*awake)(void)) {
    if (!text || size<2 || !awake) return -EINVAL;
    text[0]=0;
    using Rails=nx_usb::SharedRails;
    Rails rails{};
    const int rc=nx_monitor_call(awake,[&](const br_arbiter &arb,auto read,auto ready) {
        nx_usb::ObserverGuard guard;
        if (!guard.ready() || !ready()) return -EBUSY;
        bool lost=false;
        rails=nx_usb::readSharedRails(arb,[&](int apid,unsigned reg,uint8_t *v) {
            if (lost || !ready()) { lost=true; return 2; }
            const int status=read(apid,uint8_t(reg),v);
            if (!ready()) lost=true;
            return status ? status : (lost ? 2 : 0);
        });
        if (rails.state==Rails::TimedOut) guard.poison();
        return lost || !ready() ? -EBUSY : 0;
    });
    if (rc) return rc;
    const auto &l=rails.l15b, &s=rails.s6g;
    int n=snprintf(text,size,
        "rails=preclaim st=%d page=%03x l15b=%04x/%02x/%02x/%u/%u s6g=%04x/%02x/%02x/%u/%u applied=0",
        int(rails.state),rails.page,l.kind,l.status,l.enable,l.requested,l.applied,
        s.kind,s.status,s.enable,s.requested,s.applied);
    if (n<=0 || unsigned(n)>=size) {text[0]=0; return -EOVERFLOW;}
    if (rails.state==Rails::Unstable && rails.change) {
        const int extra=snprintf(text+n,size-unsigned(n)," change=%s previous=%02x",
                                 rails.change,rails.previousStatus);
        if (extra<=0 || unsigned(extra)>=size-unsigned(n)) {text[0]=0; return -EOVERFLOW;}
        n+=extra;
    }
    return n;
}

// This one-shot check never feeds nxInputCache or publishes an AC change.
extern "C" int nx_scpq_before_claim(char *text,unsigned size,bool (*awake)(void)) {
    return nx_monitor_observe(text,size,awake,[](const br_arbiter &arb,auto read,auto ready) {
        return nx_scpq::observe(arb,read,ready,nullptr);
    });
}

#if defined(NX729J_WCN) && NX729J_WCN
// Same read allowlist as the standalone fan observer. Never change the
// shared L16B request or configure the tachometer pin. A timeout must reach
// the observer guard even if the lease is lost during the transaction.
extern "C" int nx_fan_lpg_observe(nx_fan::Lpg *out,bool (*awake)(void)) {
    if (!out || !awake) return -EINVAL;
    using Lpg=nx_fan::Lpg;
    *out={Lpg::Busy};
    Lpg sample{};
    const int rc=nx_monitor_call(awake,[&](const br_arbiter &arb,auto read,auto ready) {
        bool lost=false;
        auto guarded=[&](int apid,uint8_t reg,uint8_t *value) {
            if (lost || !ready()) {lost=true; return 2;}
            const int result=read(apid,reg,value);
            if (!ready()) lost=true;
            return result ? result : (lost ? 2 : 0);
        };
        if (!ready()) return -EBUSY;
        sample=nx_fan::sampleLpg(arb,guarded);
        if (lost || !ready()) return -EBUSY;
        if (sample.state==Lpg::Ok) sample.route=nx_fan::sampleRoute(arb,guarded);
        if (lost || !ready()) return -EBUSY;
        if (sample.route.state==Lpg::Ok) sample.rail=nx_fan::sampleRail(arb,guarded);
        return lost || !ready() ? -EBUSY : 0;
    });
    if (!rc) *out=sample;
    return rc;
}
#endif
