// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8550, PM8550B and PM8550B Lite alarm readout, NX729J DTBO 14.
// qcom-spmi-temp-alarm.ko and Linux 6.18.66 qcom-spmi-temp-alarm.c.
// Observe the hardware stage and programmed trips only. Never synthesize
// die temperatures, force the monitor on, clear IRQs or change trips.
#pragma once
#include "NxUsbObserver.h"
#include "NxUsbSense.h"

namespace nx_alarm {
constexpr unsigned pages[]={0x10a,0x70a,0x70c};
struct Reading {
    enum : int { Skipped=0, Inactive=1, Valid=2, Layout=-1, Mapping=-2, Timeout=-3,
                 Denied=-4, Identity=-5, Invalid=-6, Changed=-7, Busy=-8 };
    int state=Skipped;
    uint8_t sub=0,major=0,minor=0,ctl=0,status=0,config[3]{};
    // Keep arbiter errors separate from thermal/IRQ status. Denied is
    // the legacy aggregate return code for any completed command error.
    unsigned failedPage=0;
    uint8_t failedReg=0,failedPass=0,bus=0;
    unsigned count() const { return sub==0xc0 ? 2u : major>=2 ? 3u : 1u; }
    unsigned offset(unsigned i) const { return sub==0xc0 ? 0x50+i : major>=2 ? 0x47+i : 0x40; }
    unsigned stage() const {
        constexpr unsigned level[]={0,1,1,2,2,3,3,3};
        return sub==0xc0 ? status&1u : level[(status>>4)&7u];
    }
    // Millidegrees C. No software-only middle threshold for Lite.
    bool limits(unsigned (&mc)[3]) const {
        if (sub==0xc0) {
            constexpr unsigned warn[]={115000,125000,135000,145000};
            constexpr unsigned cut[]={135000,145000,160000,175000};
            mc[0]=warn[(config[0]>>2)&3];
            mc[1]=0;
            mc[2]=cut[(config[1]>>2)&3];
            return mc[0]<mc[2];
        }
        if (sub!=9) return false;
        if (major>=2) {
            if (config[0]>63 || config[1]>127 || config[2]>127) return false;
            for (unsigned i=0;i<3;++i) mc[i]=80000u+625u*config[i];
        } else {
            const unsigned extra=(config[0]&3u)*5000;
            mc[0]=(major?90000u:105000u)+extra;
            mc[1]=(major?110000u:125000u)+extra;
            mc[2]=(major?140000u:145000u)+extra;
        }
        return mc[0]<mc[1] && mc[1]<mc[2];
    }
};
struct Snapshot {
    Reading sensor[3]{};
    template<class Print> int format(char *text,unsigned size,Print print) const {
        if (!text || !size) return -1;
        unsigned used=0;
        auto append=[&](const char *fmt,auto... args) {
            const int n=print(text+used,size-used,fmt,args...);
            if (n<=0 || unsigned(n)>=size-used) { text[0]=0; return false; }
            used+=unsigned(n);
            return true;
        };
        if (!append("%s","PMALARM")) return -1;
        for (unsigned i=0;i<3;++i) {
            const auto &r=sensor[i];
            if (!append(" page=%03x st=%d",pages[i],r.state)) return -1;
            if ((r.state==Reading::Denied || r.state==Reading::Timeout) && r.failedPass &&
                !append(" fail=%03x/%02x/%u bus=%02x",r.failedPage,unsigned(r.failedReg),
                        unsigned(r.failedPass),unsigned(r.bus))) return -1;
            if (r.state<=0) continue;
            if (!append(" rev=%02x/%02x ctl=%02x",unsigned(r.major),unsigned(r.minor),unsigned(r.ctl))) return -1;
            if (r.state==Reading::Inactive) continue;
            if (!append(" status=%02x stage=%u cfg=%02x",unsigned(r.status),r.stage(),unsigned(r.config[0]))) return -1;
            for (unsigned j=1;j<r.count();++j)
                if (!append("/%02x",unsigned(r.config[j]))) return -1;
            unsigned mc[3]{};
            if (!r.limits(mc)) {
                if (!append("%s"," trip_mc=na")) return -1;
            } else if (mc[1]) {
                if (!append(" trip_mc=%u/%u/%u",mc[0],mc[1],mc[2])) return -1;
            } else if (!append(" trip_mc=%u/na/%u",mc[0],mc[2])) return -1;
        }
        return append("%s"," applied=0") ? int(used) : -1;
    }
};

// A status-capable reader returns the last poll of this exact transaction
// via its fourth argument. Never issue an extra poll or retry a failed read.
template<bool capture=false,class Read,class Available>
Snapshot sample(const br_arbiter &arb,Read read,Available available) {
    using namespace nx_usb::sense_detail;
    using R=Reading;
    Snapshot out{};
    nx_usb::ObserverGuard guard;
    if (!guard.ready() || !available()) { out.sensor[0].state=R::Busy; return out; }
    if (!layout(arb)) { out.sensor[0].state=R::Layout; return out; }
    for (unsigned i=0;i<3;++i) {
        const unsigned rev=i?0x701:0x101, alarm=pages[i];
        const unsigned id=i?0x5147:0x5149, subtype=i==2?0xc0:9;
        auto &result=out.sensor[i];
        if (!available()) {result.state=R::Busy;break;}
        if (!layout(arb)) {result.state=R::Changed;break;}
        Channel r{},a{};
        if (!r.find(arb,rev) || !a.find(arb,alarm) || r.apid==a.apid ||
            r.owner==UINT32_MAX || a.owner==UINT32_MAX) { result.state=R::Mapping; continue; }
        auto bound=[&]() {
            if (!available()) { result.state=R::Busy; return false; }
            if (!layout(arb) || !r.valid(arb) || !a.valid(arb)) { result.state=R::Changed; return false; }
            return true;
        };
        unsigned pass=0;
        auto get=[&](const Channel &channel,unsigned reg,uint8_t &value) {
            if (!bound()) return false;
            uint32_t status=0;
            int rc;
            if constexpr (capture) rc=read(channel.apid,uint8_t(reg),&value,&status);
            else rc=read(channel.apid,uint8_t(reg),&value);
            if (rc) {
                if (rc==1) guard.poison();
                result.state=rc==1 ? R::Timeout : R::Denied;
                if (capture && ((rc==1 && !(status&BR_STATUS_DONE)) ||
                    (rc==2 && (status&BR_STATUS_DONE) && (status&BR_STATUS_ERRORS)))) {
                    result.failedPage=(channel.map>>8)&0xfff;
                    result.failedReg=uint8_t(reg);
                    result.failedPass=uint8_t(pass);
                    result.bus=uint8_t(status&(BR_STATUS_DONE|BR_STATUS_ERRORS));
                }
                return false;
            }
            if (!bound()) return false;
            if (value==255) { result.state=R::Invalid; return false; }
            return true;
        };
        auto device=[&](const Channel &ch,unsigned want) {
            uint8_t hi=0,lo=0;
            if (!get(ch,4,hi) || !get(ch,5,lo)) return false;
            if ((unsigned(hi)<<8|lo)!=want) {result.state=R::Identity;return false;}
            return true;
        };
        auto observe=[&](R &v,const R *previous) {
            ++pass;
            v.sub=uint8_t(subtype);
            if (!device(r,id) || !device(a,0x900|subtype) || !get(a,1,v.major) ||
                !get(a,0,v.minor) || !get(a,0x46,v.ctl)) return false;
            if (previous && (previous->major!=v.major || previous->minor!=v.minor || previous->ctl!=v.ctl)) {
                result.state=R::Changed;
                return false;
            }
            if (!(v.ctl&128u)) {v.state=R::Inactive;return true;}
            if (!get(a,i==2?0x10:0x08,v.status)) return false;
            for (unsigned j=0;j<v.count();++j)
                if (!get(a,v.offset(j),v.config[j])) return false;
            v.state=R::Valid;
            return true;
        };
        R first{},last{};
        if (!observe(first,nullptr) || !observe(last,&first)) {
            if (result.state==R::Timeout || result.state==R::Busy || result.state==R::Changed) break;
            continue;
        }
        Channel tail1{},tail2{};
        if (!bound() || !tail1.find(arb,rev) || !tail2.find(arb,alarm) ||
            tail1.apid!=r.apid || tail2.apid!=a.apid || !bound()) {
            if (result.state!=R::Busy) result.state=R::Changed;
            break;
        }
        // Compare fields individually, including raw hysteresis state.
        if (first.status!=last.status || first.config[0]!=last.config[0] ||
            first.config[1]!=last.config[1] || first.config[2]!=last.config[2]) {
            result.state=R::Changed;
            break;
        }
        result=last;
    }
    return out;
}
} // namespace nx_alarm
