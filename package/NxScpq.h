// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8550B (Kohala) charger state, independent of the ADSP fuel gauge.
// BOOT.MXF.2.5.1@c60ac2f1, QcomPkg/Library/PmicLib/drivers/scpq/src/
// pm_scpq_{driver,chgr,dcdc,usb}.c and Include/api/pmic/pm/pm_scpq_*.h.
// No PMIC writes, ADC conversions, IRQ acknowledgements or role switches.
#pragma once
#include "NxUsbObserver.h"
#include "NxUsbSense.h"

namespace nx_scpq {
struct Snapshot {
    enum : int { Layout=-1, Mapping=-2, Timeout=-3, Denied=-4, Identity=-5,
                 Invalid=-6, Changed=-7, Busy=-8, Ok=2 };
    int state = Layout;
    unsigned page = 0, reg = 0; // location of a rejected read, never its value
    uint8_t chgr = 0, en = 0, ibat = 0, dcdc = 0, usb = 0;

    const char *phase() const {
        if (state != Ok) return "unknown";
        // On PK bit 3 means IBAT_OC. Only P7 uses it for FAST_LINEAR.
        if (chgr & 0x38) return "fault"; // also BAT_OV / safety timer
        if (chgr & 0x40) return "unknown";
        constexpr const char *names[] = {"inhibit","trickle","precharge","fullon",
                                         "taper","termination","pause","disabled"};
        return names[chgr & 7u];
    }
    int external() const {
        if (state != Ok) return -1;
        // Require agreement between CHGR input-valid, DCDC power path
        // and USBIN real-time plugin/collapse/UV/OV. No WLS on this board.
        if ((chgr & 0x80) && (dcdc & 0xfb) == 0xe2 && (usb & 15) == 1) return 1;
        // Unplugged NX729J: CHGR=07 DCDC=01 USBIN=04. With no input
        // valid, DCDC already on battery and PLUGIN clear, USBIN_UV alone
        // is expected. Never ignore collapse, OV, or a simultaneous GT_VT.
        if (!(chgr & 0x80) && (dcdc & 0xf3) == 1 &&
            ((usb & 31) == 0 || (usb & 31) == 4)) return 0;
        return -1;
    }
    const char *path() const {
        const int input = external();
        return input == 1 ? "usb" : input == 0 ? "battery" : "unknown";
    }
    template<class Print> int format(char *out, unsigned cap, Print print) const {
        if (!out || !cap) return -1;
        const int n = state == Ok ?
            print(out, cap, "SCPQ st=2 phase=%s path=%s chgr=%02x en=%02x ibat=%02x dcdc=%02x usb=%02x",
                  phase(), path(), unsigned(chgr), unsigned(en), unsigned(ibat), unsigned(dcdc), unsigned(usb)) :
            print(out, cap, "SCPQ st=%d page=%03x reg=%02x", state, page, reg);
        if (n <= 0 || unsigned(n) >= cap) { out[0] = 0; return -1; }
        return n;
    }
};

// A manual observation expires quickly. Pack time and source together
// so that concurrent policy readers never pair a new time with an old path.
// No background PMIC reads. Nothing here changes the system power policy.
struct InputCache {
    uint64_t value = 0;
    static constexpr uint64_t lifetimeMs = 4000;
    void clear() { __atomic_store_n(&value, 0ull, __ATOMIC_RELEASE); }
    void update(const Snapshot &s, uint64_t nowMs) {
        const int input = s.external();
        if (input < 0 || nowMs > (UINT64_MAX >> 2)) { clear(); return; }
        __atomic_store_n(&value, (nowMs << 2) | unsigned(input + 1), __ATOMIC_RELEASE);
    }
    int read(uint64_t nowMs) const {
        const uint64_t word = __atomic_load_n(&value, __ATOMIC_ACQUIRE);
        const uint64_t stamp = word >> 2;
        if (!word || nowMs < stamp || nowMs - stamp >= lifetimeMs) return -1;
        return int(word & 3) - 1;
    }
};

// Manual USB supply snapshot. A boost state is neither the connector's
// data role nor proof of voltage at an attached hub. All ICL values are
// current limits, never measured load. Keep this out of the policy cache.
struct Supply {
    Snapshot source{};
    uint8_t boost=0, apsd=0, result=0;
    uint8_t icl[4]{}; // DCDC max, after AICL, after thermal, final
    const char *otg() const {
        constexpr const char *names[]={"disabled","starting","enabled","stopping","error"};
        return source.state==Snapshot::Ok && (boost&7)<5 ? names[boost&7] : "unknown";
    }
    bool sink() const { return source.external()==1 && !(boost&7); }
    const char *port() const {
        // pm_scpq_usb_get_apsd_result_status checks bits 6..0 in descending
        // order. Bit 7 is the ICL override latch, never a charger class.
        constexpr const char *names[]={"sdp","ocp","cdp","dcp","float","qc2","qc3"};
        if (sink() && (apsd&1) && !(source.usb&0x80))
            for (int i=6;i>=0;--i) if (result&(1u<<i)) return names[i];
        return "unknown";
    }
    bool limits() const {
        if (!sink() || (source.usb&0xc0)) return false;
        // USBIN configuration reviewed up to 5000 mA. Preserve larger
        // DCDC status words verbatim rather than assuming a new range.
        for (unsigned v:icl) if (v>100) return false;
        return true;
    }
    template<class Print> int format(char *out,unsigned cap,Print print) const {
        if (!out || !cap) return -1;
        int n;
        if (source.state!=Snapshot::Ok) {
            n=print(out,cap,"USBSUPPLY st=%d page=%03x reg=%02x applied=0",
                    source.state,source.page,source.reg);
        } else {
            char currents[24]="na";
            if (limits()) {
                const int k=print(currents,sizeof currents,"%u/%u/%u/%u",
                                  icl[0]*50u,icl[1]*50u,icl[2]*50u,icl[3]*50u);
                if (k<=0 || unsigned(k)>=sizeof currents) { out[0]=0; return -1; }
            }
            n=print(out,cap,"USBSUPPLY st=2 path=%s chgr=%02x dcdc=%02x rt=%02x bst=%02x "
                    "apsd=%02x result=%02x icl=%02x%02x%02x%02x otg=%s apsd_port=%s icl_ma=%s applied=0",
                    source.path(),unsigned(source.chgr),unsigned(source.dcdc),unsigned(source.usb),
                    unsigned(boost),unsigned(apsd),unsigned(result),unsigned(icl[0]),unsigned(icl[1]),
                    unsigned(icl[2]),unsigned(icl[3]),otg(),port(),currents);
        }
        if (n<=0 || unsigned(n)>=cap) { out[0]=0; return -1; }
        return n;
    }
};

template<class Read,class Ready>
Snapshot observe(const br_arbiter &arb, Read read, Ready ready, Supply *supply) {
    using namespace nx_usb::sense_detail;
    using S = Snapshot;
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) return {S::Busy};
    if (!layout(arb)) return {S::Layout};
    // The known 0x72b TYPEC page is PK base + 0x600. Require all
    // identities before accessing any adjacent peripheral's status.
    constexpr unsigned pages[] = {revision, 0x726, 0x727, 0x729};
    constexpr unsigned kinds[] = {model, 0x02a9, 0x02aa, 0x02ac};
    Channel channels[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        if (!ready()) return {S::Busy};
        if (!channels[i].find(arb, pages[i])) return {S::Mapping, pages[i]};
    }
    S last{}, error{};
    auto byte = [&](unsigned i, uint8_t reg, uint8_t &value) {
        if (!ready()) { error={S::Busy}; return false; }
        const auto &ch = channels[i];
        error = {S::Changed, pages[i], reg};
        if (!layout(arb) || !ch.valid(arb)) return false;
        const int rc = read(ch.apid, reg, &value);
        if (rc) {
            if (rc == 1) guard.poison();
            error.state = rc == 1 ? S::Timeout : S::Denied;
            return false;
        }
        if (!ready()) { error={S::Busy}; return false; }
        return layout(arb) && ch.valid(arb);
    };
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < 4; ++i) {
            uint8_t type = 0, sub = 0;
            if (!byte(i, 4, type) || !byte(i, 5, sub)) return error;
            if ((unsigned(type) << 8 | sub) != kinds[i]) return {S::Identity, pages[i], 4};
        }
        // Only INT_RT_STS on USBIN. Neither latch nor clear registers.
        auto status = [&](unsigned i, uint8_t reg, uint8_t &field) {
            uint8_t value = 0;
            if (!byte(i, reg, value)) return false;
            if (value == 255) { error.state = S::Invalid; return false; }
            if (pass && field != value) return false;
            field = value;
            return true;
        };
        if (!status(1, 6, last.chgr) ||
            (!supply && (!status(1, 7, last.en) || !status(1, 0x0a, last.ibat))) ||
            !status(2, 0x0b, last.dcdc) || !status(3, 0x10, last.usb)) return error;
        if (supply) {
            // STATUS only. Never read USB latch/clear, start APSD, write
            // OTG_EN, or adjust a current limit. Bracket the four bytes
            // with boost, USB real-time status and both power-path flags.
            if (!status(2,0x0d,supply->boost) || !status(3,0x0a,supply->apsd) ||
                !status(3,0x0b,supply->result)) return error;
            for (unsigned j=0;j<4;++j)
                if (!status(2,uint8_t(6+j),supply->icl[j])) return error;
            auto confirm=[&](unsigned i,uint8_t reg,uint8_t before) {
                uint8_t value=0;
                return byte(i,reg,value) && value==before;
            };
            if (!confirm(2,0x0d,supply->boost) || !confirm(3,0x10,last.usb) ||
                !confirm(2,0x0b,last.dcdc) || !confirm(1,6,last.chgr)) return error;
        }
        for (unsigned i = 0; i < 4; ++i)
            if (!channels[i].valid(arb)) return {S::Changed, pages[i]};
    }
    // A contending APID can appear without changing the selected map.
    for (unsigned i = 0; i < 4; ++i) {
        Channel end{};
        if (!ready()) return {S::Busy};
        if (!layout(arb) || !end.find(arb, pages[i]) || end.apid != channels[i].apid ||
            !channels[i].valid(arb)) return {S::Changed, pages[i]};
    }
    last.state = S::Ok;
    return last;
}
template<class Read>
Snapshot sample(const br_arbiter &arb, Read read) {
    return observe(arb,read,[](){return true;},nullptr);
}
template<class Read,class Ready>
Supply supply(const br_arbiter &arb,Read read,Ready ready) {
    if (!ready()) return {{Snapshot::Busy}};
    Supply s{};
    const auto source=observe(arb,read,ready,&s);
    if (source.state!=Snapshot::Ok) return {source};
    if (!ready()) return {{Snapshot::Busy}};
    s.source=source;
    return s;
}
} // namespace nx_scpq
