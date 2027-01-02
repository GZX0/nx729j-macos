// SPDX-License-Identifier: MIT
// Exercise the same C sysctl handlers the BSD side compiles.
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct sysctl_req { const void *newptr; size_t newlen; int copy_error; };
static unsigned uid, panelReads, portReads, tempReads, steps;
static int stepRc, shortReport, direction;
static int unixnu_require_root(const struct sysctl_req *r) {
    return r->newptr && uid ? EPERM : 0;
}
static int sysctl_handle_int(void *oidp, int *v, int arg, struct sysctl_req *r) {
    (void)oidp; (void)arg;
    if (r->copy_error) return r->copy_error;
    if (r->newptr) {
        assert(!uid && r->newlen == sizeof *v);
        memcpy(v,r->newptr,sizeof *v);
    }
    return 0;
}
static char output[768];
static uint64_t ticks;
static uint64_t mach_continuous_time(void) { return ticks; }
static void absolutetime_to_nanoseconds(uint64_t time,uint64_t *ns) { *ns=time; }
static size_t copy_string(char *dst, const char *s, size_t cap) {
    size_t n=strlen(s);
    assert(cap && n<cap);
    memcpy(dst,s,n+1);
    return n;
}
static int capture(struct sysctl_req *r, const char *text, size_t n) {
    assert(!r->newptr && n<=sizeof output && text[n-1]==0);
    memcpy(output,text,n);
    return r->copy_error;
}
static int step(int v) { assert(!uid); ++steps; direction=v; return stepRc; }
static int panel(char *s,unsigned cap) {
    assert(!uid && cap==512); ++panelReads;
    if (shortReport) return shortReport;
    memcpy(s,"DSI0",4); return 4;
}
static int port(char *s,unsigned cap) {
    assert(!uid && cap==512); ++portReads;
    memcpy(s,"TypeC",5); return 5;
}
static int (*nx_panel_step)(int);
static int (*nx_panel_delta)(int);
static int (*nx_panel_status)(char *, unsigned);
static int (*nx_port_status)(char *, unsigned);
static int (*nx_tsens_status)(char *, unsigned);
static int (*nx_epss_status)(char *, unsigned);
static int epssResult=7;
static unsigned epssCalls;
static int epss(char *s,unsigned cap) {
    assert(!uid && cap==416);
    ++epssCalls;
    memcpy(s,"epss=ok",8);
    return epssResult;
}
static int (*nx_fan_status)(char *, unsigned);
static int (*nx_adsp_status)(char *, unsigned);
static int (*nx_game_status)(char *, unsigned);
static int (*nx_game_keys)(int);
static unsigned gameCalls;
static int gameKeys(int value) {
    if (value==-1) return 0;
    assert(!uid && (value==0 || value==1));
    ++gameCalls;
    return value ? -EBUSY : 0;
}
static int (*nx_pdc_status)(char *, unsigned);
static int (*nx_charge_status)(char *, unsigned);
static int (*nx_ac_sync)(int);
static int syncCalls, syncError;
static int acSync(int request) {
    if (!request) return -1;
    assert(request==1 && !uid);
    ++syncCalls;
    return syncError;
}
static int (*nx_audio_status)(char *, unsigned);
static int (*nx_bt_audit_status)(char *, unsigned);
static int (*nx_bt_audit_snapshot)(char *, unsigned);
static int (*nx_qup_submit)(unsigned);
static int (*nx_qup_snapshot)(char *,unsigned);
static unsigned qupCalls;
static int qupSubmit(unsigned v) { assert(!uid && v==qupCalls+1); return ++qupCalls==4?-EBUSY:0; }
static int qupSnapshot(char *s,unsigned size) {
    assert(size==512);
    if (shortReport) return shortReport;
    return snprintf(s,size,"qup=%u",qupCalls);
}
static int (*nx_accessory_status)(char *, unsigned);
static int (*nx_dp_switch_status)(char *, unsigned);
static int (*nx_buses_status)(char *, unsigned);
static int (*nx_adc_status)(char *, unsigned);
static int (*nx_soc_status)(char *, unsigned);
static int (*nx_bcl_status)(char *, unsigned);
static int (*nx_supply_status)(char *, unsigned);
static int (*nx_usb_rails_status)(char *, unsigned);
static int (*nx_alarm_status)(char *, unsigned);
static unsigned alarmReads;
static int sampleAlarm(char *s,unsigned cap) {
    assert(!uid && cap==512); ++alarmReads;
    if (shortReport) return shortReport;
    memcpy(s,"PMALARM",7); return 7;
}
static unsigned supplyReads;
static int supply(char *s,unsigned cap) {
    assert(!uid && cap==512); ++supplyReads;
    if (shortReport) return shortReport;
    memcpy(s,"USBSUPPLY",9); return 9;
}
static unsigned bclReads;
static int bcl(char *s,unsigned cap) {
    assert(!uid && cap==512); ++bclReads;
    if (shortReport) return shortReport;
    memcpy(s,"BCL",3); return 3;
}
static unsigned socReads;
static int soc(char *s,unsigned cap) {
    assert(!uid && cap==512); ++socReads;
    if (shortReport) return shortReport;
    memcpy(s,"SOC",3); return 3;
}
static unsigned adcReads;
static int adc(char *s,unsigned cap) {
    assert(!uid && cap==512); ++adcReads;
    if (shortReport) return shortReport;
    memcpy(s,"ADC",3); return 3;
}
static unsigned busReads;
static int buses(char *s, unsigned cap) {
    assert(!uid && cap==512); ++busReads;
    if (shortReport) return shortReport;
    memcpy(s,"BUSES",5); return 5;
}
static unsigned dpReads;
static int dp_switch(char *s, unsigned cap) {
    assert(!uid && cap==512); ++dpReads;
    if (shortReport) return shortReport;
    memcpy(s,"DPSW",4); return 4;
}
static unsigned accessoryReads;
static int accessory(char *s, unsigned cap) {
    assert(!uid && cap==512); ++accessoryReads;
    if (shortReport) return shortReport;
    memcpy(s,"ACCESSORY",9); return 9;
}
static unsigned btReads, btDone;
static int bt_status(char *s, unsigned cap) {
    assert(!uid && cap==512); ++btReads;
    memcpy(s,"busy",4); return 4;
}
static int bt_snapshot(char *s, unsigned cap) {
    assert(cap==512);
    if (!btReads) return -ENOENT;
    if (shortReport) return shortReport;
    memcpy(s,btDone ? "done" : "busy",4); return 4;
}
static unsigned audioReads;
static int audio(char *s, unsigned cap) {
    assert(!uid && cap==512); ++audioReads;
    if (shortReport) return shortReport;
    memcpy(s,"AUDIO",5); return 5;
}
static unsigned chargeReads;
static int charge(char *s, unsigned cap) {
    assert(!uid && cap==512); ++chargeReads;
    if (shortReport) return shortReport;
    memcpy(s,"SCPQ",4); return 4;
}
static unsigned pdcReads;
static int pdc(char *s, unsigned cap) {
    assert(!uid && cap==512); ++pdcReads;
    if (shortReport) return shortReport;
    memcpy(s,"PDC6",4); return 4;
}
static unsigned gameReads;
static int game(char *s, unsigned cap) {
    assert(!uid && cap==512); ++gameReads;
    if (shortReport) return shortReport;
    memcpy(s,"GAME",4); return 4;
}
static unsigned adspReads;
static int adsp(char *s, unsigned cap) {
    assert(!uid && cap==512); ++adspReads;
    if (shortReport) return shortReport;
    memcpy(s,"ADSP",4); return 4;
}
static unsigned fanReads;
static int fan(char *s,unsigned cap) {
    assert(!uid && cap==512); ++fanReads;
    if (shortReport) return shortReport;
    memcpy(s,"FAN",3); return 3;
}
static int temp(char *s,unsigned cap) {
    assert(!uid && cap==512); ++tempReads;
    if (shortReport) return shortReport;
    memcpy(s,"TSENS",5); return 5;
}
static int (*nx_altmode_text)(char *, size_t);
static int (*nx_pan_submit)(void);
static int (*nx_pan_text)(char *, size_t);
static int (*nx_pan_rx_text)(char *, size_t);
static int (*nx_pan_cause_text)(char *, size_t);
static int (*nx_ucsi_text)(char *, size_t);
static int (*nx_ucsi_events_text)(char *, size_t);
static int (*nx_pd_contract_text)(char *, size_t);
static int (*nx_host_text)(char *, size_t);
static int (*nx_host_submit)(unsigned);
static int (*nx_host_rearm)(unsigned);
static int (*nx_replug_check_submit)(unsigned);
static int (*nx_replug_submit)(unsigned);
static int (*nx_replug_text)(char *, size_t);
static unsigned rearms;
static int retire(unsigned g) { ++rearms; assert(!uid && g==3);return -EALREADY; }
static int (*nx_hid_submit)(unsigned);
static int (*nx_hid_outlet_submit)(unsigned);
static int (*nx_native_submit)(unsigned);
static int (*nx_native_outlet_submit)(unsigned);
static int (*nx_native_text)(char *,unsigned);
static int nativeText(char *p,unsigned cap) {
    assert(cap==768);
    if (shortReport) return shortReport;
    return snprintf(p,cap,"native=idle");
}
static int (*nx_hid_diag_text)(char *,size_t);
static int (*nx_hid_watch_text)(char *,size_t);
static int (*nx_hid_watch_submit)(unsigned);
static unsigned watchCalls;
static int watchSubmit(unsigned gen) { ++watchCalls; assert(!uid && (!gen || gen==2)); return 0; }
static unsigned hostCalls;
static int submitHost(unsigned gen) { ++hostCalls; assert(!uid && gen==3); return -EAGAIN; }
static int (*nx_host_audit_submit)(unsigned);
static int (*nx_screen_audit_submit)(unsigned);
static int (*nx_screen_check_submit)(unsigned);
static int (*nx_screen_hid_submit)(unsigned);
static int (*nx_dpair_submit)(unsigned);
static int (*nx_aux_check_submit)(unsigned);
static int (*nx_aux_submit)(unsigned);
static int (*nx_aux_text)(char *, size_t);
static int (*nx_rbr_submit)(unsigned);
static int (*nx_rbr_text)(char *, size_t);
static int (*nx_chart_submit)(unsigned);
static int (*nx_chart_text)(char *, size_t);
static int (*nx_scan_check_submit)(unsigned);
static int (*nx_scan_submit)(unsigned);
static int (*nx_desk_check_submit)(unsigned);
static int (*nx_desk_submit)(unsigned);
static int (*nx_dock_check_submit)(unsigned);
static int (*nx_dock_submit)(unsigned);
static int (*nx_dock_native_submit)(unsigned);
static int (*nx_park_check_submit)(unsigned);
static int (*nx_park_submit)(unsigned);
static int (*nx_park_text)(char *, size_t);
static int (*nx_pc_check_submit)(unsigned);
static int (*nx_pc_submit)(unsigned);
static int (*nx_pc_stop)(unsigned);
static int (*nx_ncm_submit)(unsigned);
static int (*nx_ncm_text)(char *, size_t);
static int (*nx_pc_text)(char *, size_t);
static int (*nx_desk_stop_submit)(unsigned);
static int (*nx_desk_text)(char *, size_t);
static int (*nx_scan_text)(char *, size_t);
static int (*nx_ss_read_submit)(unsigned);
static int (*nx_ss_cold_read_submit)(unsigned);
static int (*nx_ss_check_submit)(unsigned);
static int (*nx_ss_submit)(unsigned);
static int (*nx_ss_hid_submit)(unsigned);
static int (*nx_ss_cold_check_submit)(unsigned);
static int (*nx_ss_cold_submit)(unsigned);
static int (*nx_ss_cold_hid_submit)(unsigned);
static int (*nx_dpair_check_submit)(unsigned);
static int (*nx_host_audit_text)(char *, size_t);
static int (*nx_host_rails_text)(char *, size_t);
static unsigned auditCalls, auditReads, auditGen;
static int submitAudit(unsigned gen) {
    assert(!uid && gen>=2);
    ++auditCalls; auditGen=gen;
    return gen==2 ? 0 : -EBUSY;
}
static int auditText(char *s, size_t cap) {
    assert(cap==512);
    ++auditReads;
    if (shortReport) return shortReport;
    memcpy(s,"audit=idle",10);
    return 10;
}
static int (*nx_ucsi_submit)(void);
static int (*nx_usb_input_text)(char *, size_t);
static int (*nx_usb_input_submit)(void);
static int (*nx_power_sensor_text)(char *, size_t);
static int (*nx_power_sensor_submit)(unsigned);
static int (*nx_sensors_submit)(void);
static int (*nx_sensors_text)(char *, size_t);
static int (*nx_trial_submit)(unsigned);
static int (*nx_pan_refresh_submit)(unsigned);
static int (*nx_pan_refresh_text)(char *, size_t);
static int (*nx_domain_submit)(unsigned);
static int (*nx_domains_text)(char *, size_t);
static int (*nx_trial_text)(char *, size_t);
static unsigned trial;
static int try_one(unsigned id) { assert(!uid); trial=id; return -EBUSY; }
static int queries;
static int submit(void) { assert(uid==0); ++queries; return -EAGAIN; }
static int ncm_status(char *s, size_t cap) {
    assert(cap==768);
    if (shortReport) {
        if (shortReport>0 && (size_t)shortReport<cap) memset(s,'9',(size_t)shortReport);
        return shortReport;
    }
    memcpy(s,"ncm=idle",8);
    return 8;
}
static int alt(char *s, size_t cap) {
    assert(cap == 512);
    if (shortReport) return shortReport;
    memcpy(s,"alt=unknown",11);
    return 11;
}
#define strlcpy copy_string
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_OUT capture
#define BDE_DC
enum {CTLTYPE_INT=1, CTLTYPE_STRING=2, CTLFLAG_RD=4, CTLFLAG_RW=12, CTLFLAG_LOCKED=16};
struct registration { int arg, flags; const char *desc; int (*fn) SYSCTL_HANDLER_ARGS; };
#define SYSCTL_PROC(parent,oid,name,flags,ptr,arg,fn,fmt,desc) \
    static const struct registration name = {arg,flags,desc,fn}
#include "NxHardwareControls.h"
static int run(struct registration reg, struct sysctl_req *req) {
    assert(*reg.desc && (reg.flags & CTLFLAG_LOCKED));
    return reg.fn(NULL,NULL,reg.arg,req);
}
static void checkHostAudit(void) {
    int value=3;
    struct sysctl_req read={0}, write={&value,sizeof value,0};
    assert(nxhost_rails.flags==(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED));
    assert(run(nxhost_rails,&read)==ENOTSUP && run(nxhost_rails,&write)==EPERM);
    nx_host_rails_text=auditText;
    assert(!run(nxhost_rails,&read) && !strcmp(output,"audit=idle") && auditReads==1);
    assert(run(nxhost_rails,&write)==EPERM && auditReads==1);
    nx_host_rails_text=NULL; auditReads=0;
    assert(nxhost_audit.flags==(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED));
    assert(nxhost_audit_start.flags==(CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED));
    assert(!run(nxhost_audit_start,&read) && run(nxhost_audit,&read)==ENOTSUP);
    assert(run(nxhost_audit_start,&write)==ENOTSUP);
    nx_host_audit_submit=submitAudit;
    assert(run(nxhost_audit_start,&write)==ENOTSUP);
    nx_host_audit_submit=NULL; nx_host_audit_text=auditText;
    assert(run(nxhost_audit_start,&write)==ENOTSUP);
    nx_host_audit_submit=submitAudit;
    assert(!auditCalls && !auditReads && hostCalls==1);
    uid=501;
    assert(run(nxhost_audit_start,&write)==EPERM && run(nxhost_audit,&write)==EPERM);
    assert(!run(nxhost_audit_start,&read) && !auditReads && !auditCalls);
    assert(!run(nxhost_audit,&read) && !strcmp(output,"audit=idle") && auditReads==1);
    uid=0;
    assert(run(nxhost_audit,&write)==EPERM && auditReads==1);
    for (value=-1;value<2;++value) assert(run(nxhost_audit_start,&write)==EINVAL);
    write.newlen=sizeof value+1;
    assert(run(nxhost_audit_start,&write)==EINVAL);
    write.newlen=1;
    assert(run(nxhost_audit_start,&write)==EINVAL);
    write.newlen=sizeof value; write.copy_error=EFAULT;
    assert(run(nxhost_audit_start,&write)==EFAULT && !auditCalls && auditReads==1);
    write.copy_error=0;
    assert(!run(nxhost_audit_start,&write) && auditCalls==1 && auditGen==2);
    value=3;
    assert(run(nxhost_audit_start,&write)==EBUSY && auditCalls==2 && auditGen==3);
    assert(auditReads==1 && hostCalls==1);
    shortReport=512;
    assert(run(nxhost_audit,&read)==EOVERFLOW);
    shortReport=0; read.copy_error=EFAULT;
    assert(run(nxhost_audit,&read)==EFAULT);
    read.copy_error=0;
    assert(!run(nxhost,&read) && !strcmp(output,"alt=unknown"));
    assert(run(nxhost_start,&write)==EAGAIN && hostCalls==2);
    assert(auditReads==3 && auditCalls==2 && !queries && !nx_hw_generation);
    assert(!run(nxscreen_audit_start,&read) && run(nxscreen_audit_start,&write)==ENOTSUP);
    nx_host_audit_submit=NULL;
    nx_screen_audit_submit=submitAudit;
    uid=501;
    assert(run(nxscreen_audit_start,&write)==EPERM);
    uid=0;
    value=1;
    assert(run(nxscreen_audit_start,&write)==EINVAL);
    value=3;
    assert(run(nxscreen_audit_start,&write)==EBUSY && auditCalls==3 && hostCalls==2);
    assert(run(nxhost_audit_start,&write)==ENOTSUP);
}
static void checkQup(void) {
    int value=1;
    struct sysctl_req read={0}, write={&value,sizeof value,0};
    assert(nxqup.flags==(CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED));
    assert(nxqup_start.flags==(CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED));
    assert(!run(nxqup_start,&read) && run(nxqup,&read)==ENOTSUP);
    assert(run(nxqup_start,&write)==ENOTSUP);
    nx_qup_submit=qupSubmit;
    assert(run(nxqup_start,&write)==ENOTSUP);
    nx_qup_snapshot=qupSnapshot;
    uid=501;
    assert(run(nxqup_start,&write)==EPERM && run(nxqup,&write)==EPERM);
    assert(!run(nxqup,&read) && !strcmp(output,"qup=0"));
    uid=0;
    assert(run(nxqup,&write)==EPERM);
    write.newlen=1;
    assert(run(nxqup_start,&write)==EINVAL);
    write.newlen=sizeof value;
    write.copy_error=EFAULT;
    assert(run(nxqup_start,&write)==EFAULT);
    write.copy_error=0;
    for (value=-1;value<=12;++value)
        assert(run(nxqup_start,&write)==(value<1||value>11?EINVAL:value==4?EBUSY:0));
    assert(!run(nxqup,&read) && !strcmp(output,"qup=11"));
    shortReport=-EBUSY;
    assert(run(nxqup,&read)==EBUSY);
    shortReport=512;
    assert(run(nxqup,&read)==EOVERFLOW);
    shortReport=0;
    assert(qupCalls==11);
}
int main(void) {
    checkQup();
    int value=1;
    struct sysctl_req read={0}, write={&value,sizeof value,0};
    {
        assert(!run(nxepss_sample,&read) && run(nxepss,&read)==ENOENT);
        assert(run(nxepss_sample,&write)==ENOTSUP);
        nx_epss_status=epss;
        uid=501;
        assert(run(nxepss_sample,&write)==EPERM && run(nxepss,&write)==EPERM);
        uid=0; value=2;
        assert(run(nxepss_sample,&write)==EINVAL);
        value=1; write.copy_error=EFAULT;
        assert(run(nxepss_sample,&write)==EFAULT);
        write.copy_error=0; nx_hw_busy=1;
        assert(run(nxepss_sample,&write)==EBUSY && run(nxepss,&read)==EBUSY && !epssCalls);
        nx_hw_busy=0; ticks=1000000;
        assert(!run(nxepss_sample,&write) && epssCalls==1);
        ticks=23500000;
        assert(!run(nxepss,&read) && !strcmp(output,"gen=1 age_ms=22 epss=ok") && !nx_hw_generation);
        ticks=0;
        assert(run(nxepss,&read)==EIO);
        epssResult=-EBUSY;
        assert(run(nxepss_sample,&write)==EBUSY && run(nxepss,&read)==ENOENT && epssCalls==2);
        epssResult=416;
        assert(run(nxepss_sample,&write)==EIO && run(nxepss,&read)==ENOENT && !nx_hw_busy);
        nx_epss_generation=UINT64_MAX;
        assert(run(nxepss_sample,&write)==EOVERFLOW && epssCalls==3 && !nx_hw_generation);
    }
    assert(!run(nxhost_start,&read) && run(nxhost,&read)==ENOTSUP);
    assert(run(nxhost_start,&write)==EINVAL);
    value=3; assert(run(nxhost_start,&write)==ENOTSUP);
    nx_host_text=alt; nx_host_submit=submitHost;
    uid=501; assert(run(nxhost_start,&write)==EPERM && run(nxhost,&write)==EPERM);
    uid=0; write.newlen=1; assert(run(nxhost_start,&write)==EINVAL);
    write.newlen=sizeof value; write.copy_error=EFAULT;
    assert(run(nxhost_start,&write)==EFAULT && !hostCalls);
    write.copy_error=0;
    assert(run(nxhost_start,&write)==EAGAIN && hostCalls==1);
    assert(!run(nxhost,&read) && hostCalls==1);
    checkHostAudit();
    {
        assert(!run(nxhost_rearm,&read) && run(nxhost_rearm,&write)==ENOTSUP);
        nx_host_rearm=retire;
        uid=501;assert(run(nxhost_rearm,&write)==EPERM && !rearms);
        uid=0; write.copy_error=EFAULT;
        assert(run(nxhost_rearm,&write)==EFAULT && !rearms);
        write.copy_error=0; value=1; assert(run(nxhost_rearm,&write)==EINVAL && !rearms);
        value=3; assert(run(nxhost_rearm,&write)==EALREADY && rearms==1 && hostCalls==2);
    }
    {
        int v=1;
        struct sysctl_req rd={0},wr={&v,sizeof v,0};
        assert(run(nxgamekeys,&rd)==ENOTSUP && run(nxgamekeys,&wr)==ENOTSUP);
        nx_game_keys=gameKeys;
        uid=501;
        assert(!run(nxgamekeys,&rd) && run(nxgamekeys,&wr)==EPERM);
        uid=0; wr.newlen=1;
        assert(run(nxgamekeys,&wr)==EINVAL);
        wr.newlen=sizeof v;wr.copy_error=EFAULT;
        assert(run(nxgamekeys,&wr)==EFAULT);
        wr.copy_error=0;v=-1;
        assert(run(nxgamekeys,&wr)==EINVAL);
        v=2;assert(run(nxgamekeys,&wr)==EINVAL && !gameCalls);
        v=1;assert(run(nxgamekeys,&wr)==EBUSY && gameCalls==1);
        v=0;assert(!run(nxgamekeys,&wr) && gameCalls==2);
    }
    assert(!run(nxhid_start,&read) && run(nxhid_start,&write)==ENOTSUP);
    assert(run(nxhid_diag,&read)==ENOTSUP && run(nxhid_diag,&write)==EPERM);
    nx_hid_diag_text=auditText;
    assert(!run(nxhid_diag,&read));
    assert(!run(nxhid_outlets,&read) && run(nxhid_outlets,&write)==ENOTSUP);
    nx_hid_outlet_submit=try_one;
    uid=501; assert(run(nxhid_outlets,&write)==EPERM);
    uid=0; value=1; assert(run(nxhid_outlets,&write)==EINVAL);
    value=2; write.newlen=1; assert(run(nxhid_outlets,&write)==EINVAL);
    write.newlen=sizeof(value); assert(run(nxhid_outlets,&write)==EBUSY && trial==2);
    trial=0;
    nx_hid_submit=submitAudit;
    value=2;
    assert(run(nxhid_keep,&write)==ENOTSUP && run(nxhid_watch,&read)==ENOTSUP);
    nx_hid_watch_text=auditText; nx_hid_watch_submit=watchSubmit;
    uid=501; assert(run(nxhid_keep,&write)==EPERM && run(nxhid_watch,&write)==EPERM);
    uid=0; value=-1; assert(run(nxhid_keep,&write)==EINVAL);
    value=1; assert(run(nxhid_keep,&write)==EINVAL);
    value=2; write.newlen=1; assert(run(nxhid_keep,&write)==EINVAL);
    write.newlen=sizeof value;
    assert(!run(nxhid_keep,&read) && !run(nxhid_watch,&read) && !watchCalls);
    assert(!run(nxnative_start,&read) && run(nxnative,&read)==ENOTSUP);
    assert(run(nxnative,&write)==EPERM && run(nxnative_start,&write)==EINVAL);
    value=3; assert(run(nxnative_start,&write)==ENOTSUP);
    nx_native_submit=try_one;
    assert(run(nxnative_start,&write)==ENOTSUP);
    nx_native_text=nativeText;
    assert(!run(nxnative,&read) && !strcmp(output,"native=idle"));
    uid=501;assert(run(nxnative_start,&write)==EPERM && !run(nxnative,&read));
    uid=0;write.newlen=3;assert(run(nxnative_start,&write)==EINVAL);
    write.newlen=sizeof value;write.copy_error=EFAULT;assert(run(nxnative_start,&write)==EFAULT);
    write.copy_error=0;assert(run(nxnative_start,&write)==EBUSY && trial==3);
    trial=0; value=1;
    assert(!run(nxusb_start,&read) && run(nxusb_start,&write)==EINVAL && trial==0);
    value=3; uid=501; assert(run(nxusb_start,&write)==EPERM && trial==0);
    uid=0; assert(run(nxusb_start,&write)==EBUSY && trial==3);
    trial=0;
    assert(!run(nxnative_outlets,&read) && run(nxnative_outlets,&write)==ENOTSUP && !trial);
    nx_native_outlet_submit=try_one;
    uid=501;assert(run(nxnative_outlets,&write)==EPERM && !trial);
    uid=0;value=2;assert(run(nxnative_outlets,&write)==EINVAL && !trial);
    value=3;write.newlen=1;assert(run(nxnative_outlets,&write)==EINVAL && !trial);
    write.newlen=sizeof value;write.copy_error=EFAULT;assert(run(nxnative_outlets,&write)==EFAULT && !trial);
    write.copy_error=0;assert(run(nxnative_outlets,&write)==EBUSY && trial==3);
    shortReport=768;assert(run(nxnative,&read)==EOVERFLOW);
    shortReport=-EBUSY;assert(run(nxnative,&read)==EBUSY);
    shortReport=0;trial=0;value=2;
    assert(!run(nxhid_keep,&write) && watchCalls==1);
    value=0; assert(!run(nxhid_keep,&write) && watchCalls==2);
    uid=501; assert(run(nxhid_start,&write)==EPERM);
    uid=0; value=2; assert(!run(nxhid_start,&write) && auditGen==2 && hostCalls==2);
    value=1;
    assert(run(nxscreen_hid_check,&write)==EINVAL && run(nxscreen_hid_start,&write)==EINVAL);
    assert(!run(nxscreen_hid_check,&read) && !run(nxscreen_hid_start,&read));
    value=3;
    nx_screen_check_submit=submitAudit;
    assert(run(nxscreen_hid_check,&write)==ENOTSUP && run(nxscreen_hid_start,&write)==ENOTSUP);
    nx_screen_hid_submit=submitHost;
    uid=501;
    assert(run(nxscreen_hid_check,&write)==EPERM && run(nxscreen_hid_start,&write)==EPERM);
    uid=0;
    write.newlen=1;
    assert(run(nxscreen_hid_start,&write)==EINVAL);
    write.newlen=sizeof value;
    assert(run(nxscreen_hid_check,&write)==EBUSY && hostCalls==2);
    assert(run(nxscreen_hid_start,&write)==EAGAIN && hostCalls==3);
    assert(!run(nxdpair_check,&read) && !run(nxdpair_start,&read));
    assert(run(nxdpair_check,&write)==ENOTSUP && run(nxdpair_start,&write)==ENOTSUP);
    nx_dpair_check_submit=submitAudit; nx_dpair_submit=submitHost;
    uid=501; assert(run(nxdpair_check,&write)==EPERM && run(nxdpair_start,&write)==EPERM);
    uid=0; value=1;
    assert(run(nxdpair_check,&write)==EINVAL && run(nxdpair_start,&write)==EINVAL);
    value=3;
    assert(run(nxdpair_check,&write)==EBUSY && run(nxdpair_start,&write)==EAGAIN && hostCalls==4);
    assert(!run(nxss_check,&read) && !run(nxss_start,&read));
    assert(run(nxss_check,&write)==ENOTSUP && run(nxss_start,&write)==ENOTSUP);
    nx_ss_check_submit=submitAudit; nx_ss_submit=submitHost;
    assert(!run(nxss_hid,&read) && run(nxss_hid,&write)==ENOTSUP);
    nx_ss_hid_submit=try_one;
    uid=501; assert(run(nxss_hid,&write)==EPERM);
    uid=0; value=1; assert(run(nxss_hid,&write)==EINVAL);
    value=3; write.newlen=1; assert(run(nxss_hid,&write)==EINVAL);
    write.newlen=sizeof(value); assert(run(nxss_hid,&write)==EBUSY && trial==3);
    trial=0;
    uid=501; assert(run(nxss_check,&write)==EPERM && run(nxss_start,&write)==EPERM);
    uid=0; value=1;
    assert(run(nxss_check,&write)==EINVAL && run(nxss_start,&write)==EINVAL);
    value=3;
    assert(run(nxss_check,&write)==EBUSY && run(nxss_start,&write)==EAGAIN && hostCalls==5);
    assert(!run(nxss_cold_check,&read) && !run(nxss_cold,&read) && !run(nxss_cold_hid,&read));
    assert(run(nxss_cold_check,&write)==ENOTSUP && run(nxss_cold,&write)==ENOTSUP);
    nx_ss_cold_check_submit=submitAudit; nx_ss_cold_submit=submitHost;
    assert(run(nxss_cold_hid,&write)==ENOTSUP);
    nx_ss_cold_hid_submit=try_one;
    uid=501; assert(run(nxss_cold_check,&write)==EPERM && run(nxss_cold,&write)==EPERM && run(nxss_cold_hid,&write)==EPERM);
    uid=0; value=1;
    assert(run(nxss_cold_check,&write)==EINVAL && run(nxss_cold,&write)==EINVAL && run(nxss_cold_hid,&write)==EINVAL);
    value=3; write.newlen=1; assert(run(nxss_cold,&write)==EINVAL); write.newlen=sizeof(value);
    assert(run(nxss_cold_check,&write)==EBUSY && run(nxss_cold,&write)==EAGAIN && hostCalls==6);
    assert(run(nxss_cold_hid,&write)==EBUSY && trial==3);
    assert(!run(nxss_read,&read) && !run(nxss_cold_read,&read));
    assert(run(nxss_read,&write)==EINVAL && run(nxss_cold_read,&write)==EINVAL);
    value=4;assert(run(nxss_read,&write)==ENOTSUP && run(nxss_cold_read,&write)==ENOTSUP);
    nx_ss_read_submit=try_one;
    assert(run(nxss_cold_read,&write)==ENOTSUP);
    nx_ss_cold_read_submit=try_one;
    uid=501;assert(run(nxss_read,&write)==EPERM && run(nxss_cold_read,&write)==EPERM);
    uid=0;write.newlen=1;assert(run(nxss_read,&write)==EINVAL && run(nxss_cold_read,&write)==EINVAL);
    write.newlen=sizeof(value);assert(run(nxss_read,&write)==EBUSY && trial==4);
    value=5;assert(run(nxss_cold_read,&write)==EBUSY && trial==5);
    value=trial=3;
    trial=0;
    assert(!run(nxaux_check,&read) && !run(nxaux_probe,&read) && run(nxaux,&read)==ENOTSUP);
    assert(run(nxaux_check,&write)==ENOTSUP && run(nxaux_probe,&write)==ENOTSUP);
    nx_aux_check_submit=submitAudit; nx_aux_submit=submitHost; nx_aux_text=alt;
    uid=501; assert(run(nxaux_check,&write)==EPERM && run(nxaux_probe,&write)==EPERM);
    uid=0; value=2;
    assert(run(nxaux_check,&write)==EINVAL && run(nxaux_probe,&write)==EINVAL);
    value=3;
    assert(run(nxaux_check,&write)==EBUSY && run(nxaux_probe,&write)==EAGAIN && hostCalls==7);
    assert(run(nxaux,&write)==EPERM);
    assert(!run(nxdp_train,&read) && run(nxdp_link,&read)==ENOTSUP && run(nxdp_train,&write)==ENOTSUP);
    nx_rbr_submit=try_one;
    assert(run(nxdp_train,&write)==ENOTSUP && !trial);
    nx_rbr_text=alt;
    uid=501;
    assert(!run(nxdp_link,&read) && run(nxdp_link,&write)==EPERM && run(nxdp_train,&write)==EPERM);
    uid=0; value=1;
    assert(run(nxdp_train,&write)==EINVAL && !trial);
    value=3;
    assert(run(nxdp_train,&write)==EBUSY && trial==3 && hostCalls==7);
    trial=0; value=11;
    assert(!run(nxdp_pattern,&read) && run(nxdp_video,&read)==ENOTSUP && run(nxdp_pattern,&write)==ENOTSUP);
    nx_chart_submit=try_one;
    assert(run(nxdp_pattern,&write)==ENOTSUP && !trial);
    nx_chart_text=alt;
    uid=501;
    assert(!run(nxdp_video,&read) && run(nxdp_video,&write)==EPERM && run(nxdp_pattern,&write)==EPERM);
    uid=0; value=2;
    assert(run(nxdp_pattern,&write)==EINVAL && !trial);
    value=13;
    assert(run(nxdp_pattern,&write)==EBUSY && trial==13 && hostCalls==7);
    trial=0;
    assert(!run(nxdp_scan_check,&read) && !run(nxdp_scan,&read) && run(nxdp_plane,&read)==ENOTSUP);
    assert(run(nxdp_scan_check,&write)==ENOTSUP && run(nxdp_scan,&write)==ENOTSUP);
    nx_scan_check_submit=try_one; nx_scan_submit=try_one;
    assert(run(nxdp_scan,&write)==ENOTSUP && !trial);
    nx_scan_text=alt;
    uid=501;
    assert(run(nxdp_scan_check,&write)==EPERM && run(nxdp_scan,&write)==EPERM && run(nxdp_plane,&write)==EPERM);
    assert(!run(nxdp_plane,&read) && !trial);
    uid=0; value=2;
    assert(run(nxdp_scan,&write)==EINVAL && !trial);
    assert(run(nxdp_scan_check,&write)==EBUSY && trial==2);
    value=3;
    assert(run(nxdp_scan,&write)==EBUSY && trial==3 && hostCalls==7);
    trial=0;
    assert(!run(nxdp_desk_check,&read) && !run(nxdp_desktop,&read) && run(nxdp_session,&read)==ENOTSUP);
    assert(run(nxdp_desk_check,&write)==ENOTSUP && run(nxdp_desktop,&write)==ENOTSUP);
    nx_desk_check_submit=try_one; nx_desk_submit=try_one;
    assert(run(nxdp_desktop,&write)==ENOTSUP && !trial);
    nx_desk_text=alt;
    assert(!run(nxdp_stop,&read) && run(nxdp_stop,&write)==ENOTSUP && run(nxdp_desktop,&write)==ENOTSUP);
    nx_desk_stop_submit=try_one;
    uid=501;
    assert(run(nxdp_stop,&write)==EPERM);
    assert(run(nxdp_desk_check,&write)==EPERM && run(nxdp_desktop,&write)==EPERM && run(nxdp_session,&write)==EPERM);
    assert(!run(nxdp_session,&read) && !trial);
    uid=0; value=2;
    assert(run(nxdp_desktop,&write)==EINVAL && !trial);
    assert(run(nxdp_stop,&write)==EINVAL && !trial);
    assert(run(nxdp_desk_check,&write)==EBUSY && trial==2);
    value=3;
    assert(run(nxdp_desktop,&write)==EBUSY && trial==3 && hostCalls==7);
    value=17;
    assert(run(nxdp_stop,&write)==EBUSY && trial==17 && hostCalls==7);
    trial=0;
    assert(!run(nxdp_hid_check,&read) && !run(nxdp_hid_start,&read));
    assert(run(nxdp_hid_check,&write)==ENOTSUP && run(nxdp_hid_start,&write)==ENOTSUP);
    nx_dock_check_submit=try_one;
    assert(run(nxdp_hid_check,&write)==ENOTSUP && !trial);
    nx_dock_submit=try_one;
    uid=501;
    assert(run(nxdp_hid_check,&write)==EPERM && run(nxdp_hid_start,&write)==EPERM && !trial);
    uid=0; value=2;
    assert(run(nxdp_hid_start,&write)==EINVAL && !trial);
    assert(run(nxdp_hid_check,&write)==EBUSY && trial==2);
    value=3;
    assert(run(nxdp_hid_start,&write)==EBUSY && trial==3 && hostCalls==7);
    trial=0;
    assert(!run(nxdp_native,&read) && run(nxdp_native,&write)==ENOTSUP && !trial);
    nx_dock_native_submit=try_one;
    uid=501;assert(run(nxdp_native,&write)==EPERM && !trial);
    uid=0;value=2;assert(run(nxdp_native,&write)==EINVAL && !trial);
    value=3;write.newlen=1;assert(run(nxdp_native,&write)==EINVAL && !trial);
    write.newlen=sizeof value;write.copy_error=EFAULT;assert(run(nxdp_native,&write)==EFAULT && !trial);
    write.copy_error=0;assert(run(nxdp_native,&write)==EBUSY && trial==3 && hostCalls==7);
    trial=0;
    assert(!run(nxdp_pipe_check,&read) && !run(nxdp_pipe_park,&read) && run(nxdp_pipe,&read)==ENOTSUP);
    assert(run(nxdp_pipe_check,&write)==ENOTSUP && run(nxdp_pipe_park,&write)==ENOTSUP);
    nx_park_check_submit=try_one;
    nx_park_submit=try_one;
    assert(run(nxdp_pipe_check,&write)==ENOTSUP && !trial);
    nx_park_text=alt;
    uid=501;
    assert(run(nxdp_pipe_check,&write)==EPERM && run(nxdp_pipe_park,&write)==EPERM);
    assert(!run(nxdp_pipe,&read) && run(nxdp_pipe,&write)==EPERM && !trial);
    uid=0; value=1;
    assert(run(nxdp_pipe_check,&write)==EINVAL && !trial);
    value=2;
    assert(run(nxdp_pipe_park,&write)==EINVAL && !trial);
    assert(run(nxdp_pipe_check,&write)==EBUSY && trial==2);
    value=3;
    assert(run(nxdp_pipe_park,&write)==EBUSY && trial==3 && hostCalls==7);
    trial=0;value=4;
    assert(!run(nxacm_check,&read) && !run(nxacm_start,&read) && !run(nxacm_stop,&read));
    assert(run(nxacm_check,&write)==ENOTSUP && run(nxacm_start,&write)==ENOTSUP &&
           run(nxacm_stop,&write)==ENOTSUP && run(nxacm,&read)==ENOTSUP && !trial);
    nx_pc_check_submit=try_one; nx_pc_submit=try_one; nx_pc_text=alt;
    assert(run(nxacm_start,&write)==ENOTSUP && !trial);
    nx_pc_stop=try_one;
    uid=501;
    assert(run(nxacm_check,&write)==EPERM && run(nxacm_start,&write)==EPERM &&
           run(nxacm_stop,&write)==EPERM && !run(nxacm,&read) && run(nxacm,&write)==EPERM && !trial);
    uid=0;value=2;
    assert(run(nxacm_check,&write)==EINVAL && !trial);
    value=3;
    assert(run(nxacm_start,&write)==EINVAL && run(nxacm_stop,&write)==EINVAL && !trial);
    assert(run(nxacm_check,&write)==EBUSY && trial==3);
    value=4; write.newlen=2;
    assert(run(nxacm_start,&write)==EINVAL && trial==3);
    write.newlen=sizeof value;
    assert(run(nxacm_start,&write)==EBUSY && trial==4 && hostCalls==7);
    value=5; nx_pc_text=NULL;
    assert(run(nxacm_start,&write)==ENOTSUP && run(nxacm_stop,&write)==EBUSY && trial==5);
    nx_pc_text=alt;
    trial=0;
    assert(!run(nxncm_start,&read) && run(nxncm,&read)==ENOTSUP &&
           run(nxncm_start,&write)==ENOTSUP && !trial);
    nx_ncm_submit=try_one;nx_ncm_text=ncm_status;
    uid=501;
    assert(!run(nxncm,&read) && run(nxncm,&write)==EPERM &&
           run(nxncm_start,&write)==EPERM && !trial);
    assert(!strcmp(output,"ncm=idle"));
    shortReport=767;
    assert(!run(nxncm,&read) && strlen(output)==767);
    shortReport=768;
    assert(run(nxncm,&read)==EOVERFLOW);
    shortReport=0;
    uid=0;value=3;
    assert(run(nxncm_start,&write)==EINVAL && !trial);
    value=4;write.newlen=2;
    assert(run(nxncm_start,&write)==EINVAL && !trial);
    write.newlen=sizeof value;nx_pc_stop=NULL;
    assert(run(nxncm_start,&write)==ENOTSUP && !trial);
    nx_pc_stop=try_one;
    assert(run(nxncm_start,&write)==EBUSY && trial==4);
    trial=0;
    assert(!run(nxreplug_start,&read) && !run(nxreplug_check,&read));
    assert(run(nxreplug_start,&write)==ENOTSUP && run(nxreplug_check,&write)==ENOTSUP &&
           run(nxreplug,&read)==ENOTSUP && !trial);
    nx_replug_check_submit=nx_replug_submit=try_one;
    assert(run(nxreplug_start,&write)==ENOTSUP && !trial);
    nx_replug_text=alt;
    uid=501;
    assert(run(nxreplug_start,&write)==EPERM && run(nxreplug_check,&write)==EPERM &&
           run(nxreplug,&write)==EPERM && !run(nxreplug,&read) && !trial);
    uid=0; value=2;
    assert(run(nxreplug_check,&write)==EINVAL && !trial);
    value=3;
    assert(run(nxreplug_start,&write)==EINVAL && !trial);
    assert(run(nxreplug_check,&write)==EBUSY && trial==3);
    value=4; write.newlen=1; assert(run(nxreplug_start,&write)==EINVAL && trial==3);
    write.newlen=sizeof value;
    assert(run(nxreplug_start,&write)==EBUSY && trial==4 && hostCalls==7);
    trial=0;
    value=1;
    assert(!run(nxusbrails_sample,&read) && run(nxusbrails,&read)==ENOENT);
    assert(run(nxusbrails_sample,&write)==ENOTSUP);
    nx_usb_rails_status=panel;
    uid=501;
    assert(run(nxusbrails_sample,&write)==EPERM && run(nxusbrails,&write)==EPERM);
    uid=0;
    value=2;
    assert(run(nxusbrails_sample,&write)==EINVAL && !panelReads);
    value=1; nx_hw_busy=1;
    assert(run(nxusbrails_sample,&write)==EBUSY && run(nxusbrails,&read)==EBUSY);
    nx_hw_busy=0;
    assert(!run(nxusbrails_sample,&write) && !run(nxusbrails,&read) && !strcmp(output,"DSI0"));
    assert(panelReads==1 && nx_hw_generation==0);
    shortReport=-EBUSY;
    assert(run(nxusbrails_sample,&write)==EBUSY && run(nxusbrails,&read)==ENOENT);
    assert(panelReads==2 && !nx_hw_busy);
    shortReport=panelReads=0;
    assert(run(nxacsync,&write)==ENOTSUP);
    nx_ac_sync=acSync;
    uid=501;
    assert(!run(nxacsync,&read) && run(nxacsync,&write)==EPERM && !syncCalls);
    uid=0;
    write.newlen=1;
    assert(run(nxacsync,&write)==EINVAL);
    write.newlen=sizeof value; write.copy_error=EFAULT;
    assert(run(nxacsync,&write)==EFAULT);
    write.copy_error=0;
    value=0; assert(run(nxacsync,&write)==EINVAL);
    value=2; assert(run(nxacsync,&write)==EINVAL);
    value=1; nx_hw_busy=1;
    assert(run(nxacsync,&write)==EBUSY && !syncCalls);
    nx_hw_busy=0; syncError=-EIO;
    assert(run(nxacsync,&write)==EIO && syncCalls==1 && !nx_hw_busy);
    syncError=0;
    assert(!run(nxacsync,&write) && syncCalls==2 && !nx_hw_busy && !nx_hw_generation);
    uid=501;
    assert(run(nxcache,&write)==EPERM && !run(nxcache,&read));
    assert(!strcmp(output,"cache=1 gen=0 age_ms=na/na/na/na/na/na/na/na/na/na/na/na/na/na/na/na/na/na"));
    assert(!nx_hw_generation && !panelReads && !tempReads && !alarmReads);
    nx_hw_busy=1;
    assert(run(nxcache,&read)==EBUSY);
    nx_hw_busy=0; uid=0;
    assert(!run(nxucsi_query,&read) && run(nxucsi_query,&write)==ENOTSUP);
    assert(run(nxucsi,&read)==ENOTSUP);
    nx_ucsi_submit=submit; nx_ucsi_text=alt;
    assert(run(nxucsi_events,&read)==ENOTSUP);
    nx_ucsi_events_text=alt;
    assert(!run(nxucsi_events,&read) && run(nxucsi_events,&write)==EPERM);
    assert(run(nxpd_contract,&read)==ENOTSUP && run(nxpd_contract,&write)==EPERM);
    nx_pd_contract_text=alt;
    uid=501;
    assert(!run(nxpd_contract,&read) && !strcmp(output,"alt=unknown") &&
           run(nxpd_contract,&write)==EPERM && !queries);
    assert(run(nxucsi_query,&write)==EPERM && !run(nxucsi,&read) && run(nxucsi,&write)==EPERM);
    uid=0;
    write.newlen=1;
    assert(run(nxucsi_query,&write)==EINVAL);
    write.newlen=sizeof value; write.copy_error=EFAULT;
    assert(run(nxucsi_query,&write)==EFAULT);
    write.copy_error=0; value=0;
    assert(run(nxucsi_query,&write)==EINVAL && queries==0);
    value=1;
    assert(run(nxucsi_query,&write)==EAGAIN && queries==1);
    assert(!run(nxusbinput_query,&read) && run(nxusbinput_query,&write)==ENOTSUP);
    assert(run(nxusbinput,&read)==ENOTSUP && queries==1);
    nx_usb_input_text=alt; nx_usb_input_submit=submit;
    uid=501;
    assert(!run(nxusbinput,&read) && run(nxusbinput,&write)==EPERM);
    assert(run(nxusbinput_query,&write)==EPERM && queries==1);
    uid=0;
    value=2;
    assert(run(nxusbinput_query,&write)==EINVAL && queries==1);
    value=1;
    assert(run(nxusbinput_query,&write)==EAGAIN && queries==2);
    assert(!run(nxpower_query,&read) && run(nxpower_query,&write)==ENOTSUP);
    assert(run(nxpower,&read)==ENOTSUP && queries==2 && !trial);
    nx_power_sensor_text=alt; nx_power_sensor_submit=try_one;
    uid=501;
    assert(!run(nxpower,&read) && run(nxpower,&write)==EPERM);
    assert(run(nxpower_query,&write)==EPERM && !trial);
    uid=0;
    for (value=-1; value<=9; ++value) {
        trial=0;
        if (value>=1 && value<=8)
            assert(run(nxpower_query,&write)==EBUSY && trial==(unsigned)value);
        else assert(run(nxpower_query,&write)==EINVAL && !trial);
    }
    value=1;
    assert(!run(nxpan_enable,&read) && run(nxpan_enable,&write)==ENOTSUP);
    assert(run(nxpan,&read)==ENOTSUP);
    assert(run(nxpan_rx,&read)==ENOTSUP);
    nx_pan_rx_text=alt;
    nx_pan_submit=submit; nx_pan_text=alt;
    uid=501;
    assert(run(nxpan_enable,&write)==EPERM && !run(nxpan,&read) && run(nxpan,&write)==EPERM);
    assert(run(nxpan_rx,&write)==EPERM && !run(nxpan_rx,&read) && !strcmp(output,"alt=unknown"));
    assert(run(nxpan_cause,&read)==ENOTSUP);
    nx_pan_cause_text=alt;
    assert(run(nxpan_cause,&write)==EPERM && !run(nxpan_cause,&read) && !strcmp(output,"alt=unknown"));
    assert(queries==2);
    uid=0;
    write.copy_error=EFAULT;
    assert(run(nxpan_enable,&write)==EFAULT && queries==2);
    write.copy_error=0; value=0;
    assert(run(nxpan_enable,&write)==EINVAL && queries==2);
    value=1;
    assert(run(nxpan_enable,&write)==EAGAIN && queries==3);
    assert(!run(nxdomains_query,&read) && run(nxdomains_query,&write)==ENOTSUP);
    assert(run(nxdomains,&read)==ENOTSUP && run(nxdomains,&write)==EPERM);
    assert(!run(nxpan_refresh,&read) && run(nxpan_refresh,&write)==ENOTSUP);
    assert(run(nxpan_refresh_info,&read)==ENOTSUP && run(nxpan_refresh_info,&write)==EPERM);
    nx_pan_refresh_submit=try_one; nx_pan_refresh_text=alt;
    uid=501;
    assert(!run(nxpan_refresh_info,&read) && run(nxpan_refresh,&write)==EPERM && !trial);
    uid=0; value=-1;
    assert(run(nxpan_refresh,&write)==EINVAL && !trial);
    value=0; assert(run(nxpan_refresh,&write)==EINVAL && !trial);
    value=13; assert(run(nxpan_refresh,&write)==EBUSY && trial==13);
    value=1; trial=0;
    nx_domain_submit=try_one; nx_domains_text=alt;
    uid=501;
    assert(!run(nxdomains,&read) && run(nxdomains_query,&write)==EPERM && !trial);
    uid=0;
    for (value=-1;value<=4;++value) {
        trial=0;
        if (value==1 || value==2) assert(run(nxdomains_query,&write)==EBUSY && trial==(unsigned)value);
        else assert(run(nxdomains_query,&write)==EINVAL && !trial);
    }
    value=1;
    assert(!run(nxsensors_query,&read) && run(nxsensors_query,&write)==ENOTSUP);
    assert(run(nxsensors,&read)==ENOTSUP && queries==3);
    nx_sensors_text=alt; nx_sensors_submit=submit;
    uid=501;
    assert(run(nxsensors_query,&write)==EPERM && !run(nxsensors_query,&read) && queries==3);
    assert(!run(nxsensors,&read) && run(nxsensors,&write)==EPERM);
    shortReport=512;
    assert(run(nxsensors,&read)==EOVERFLOW);
    shortReport=0;
    uid=0;
    write.newlen=1;
    assert(run(nxsensors_query,&write)==EINVAL);
    write.newlen=sizeof value; write.copy_error=EFAULT;
    assert(run(nxsensors_query,&write)==EFAULT);
    write.copy_error=0; value=2;
    assert(run(nxsensors_query,&write)==EINVAL && queries==3);
    value=1;
    assert(run(nxsensors_query,&write)==EAGAIN && queries==4);
    assert(run(nxsample,&read)==ENOTSUP && run(nxsample_query,&write)==ENOTSUP);
    nx_trial_submit=try_one; nx_trial_text=alt;
    uid=501;
    assert(!run(nxsample,&read) && run(nxsample,&write)==EPERM);
    assert(!run(nxsample_query,&read) && run(nxsample_query,&write)==EPERM && !trial);
    uid=0;
    value=0; assert(run(nxsample_query,&write)==EINVAL && !trial);
    value=7; assert(run(nxsample_query,&write)==EINVAL && !trial);
    for (value=1;value<=6;++value) assert(run(nxsample_query,&write)==EBUSY && trial==(unsigned)value);
    for (value=7;value<16384;++value) {
        const unsigned bits=(unsigned)value;
        const unsigned kind=bits%8, pass=bits/512, seen=bits/8%64;
        trial=0;
        if (pass>=1 && pass<=16 && kind>=1 && kind<=6 && !(seen & (1u<<(kind-1))))
            assert(run(nxsample_query,&write)==EBUSY && trial==bits);
        else assert(run(nxsample_query,&write)==EINVAL && !trial);
    }
    value=-1;
    assert(run(nxsample_query,&write)==EINVAL && !trial);
    value=1;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==ENOTSUP);
    nx_panel_status=panel; nx_port_status=port; nx_panel_step=step;
    uid=501;
    assert(run(nxalt,&read)==ENOTSUP);
    nx_altmode_text=alt;
    assert(run(nxalt,&write)==EPERM && !run(nxalt,&read) && !strcmp(output,"alt=unknown"));
    shortReport=512;
    assert(run(nxalt,&read)==EOVERFLOW && !steps && !panelReads && !portReads);
    shortReport=0;
    assert(!run(nxprobe,&read) && !run(nxbright,&read));
    assert(run(nxprobe,&write)==EPERM && run(nxbright,&write)==EPERM);
    assert(run(nxpanel,&read)==ENOENT && run(nxtypec,&read)==ENOENT);
    uid=0;
    assert(run(nxalt,&write)==EPERM);
    assert(run(nxpanel,&write)==EPERM && run(nxtypec,&write)==EPERM);
    write.newlen=1;
    assert(run(nxbright,&write)==EINVAL && run(nxprobe,&write)==EINVAL);
    write.newlen=sizeof value;
    write.copy_error=EFAULT;
    assert(run(nxbright,&write)==EFAULT && run(nxprobe,&write)==EFAULT);
    write.copy_error=0;
    value=19;
    assert(run(nxprobe,&write)==EINVAL && run(nxbright,&write)==EINVAL);
    value=18;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_alarm_status=sampleAlarm;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxalarms,&read)==ENOENT && !alarmReads);
    uid=0;
    assert(!run(nxprobe,&read) && !alarmReads && run(nxalarms,&write)==EPERM);
    assert(!run(nxprobe,&write) && alarmReads==1 && !chargeReads && !supplyReads && !portReads);
    uid=501;
    assert(!run(nxalarms,&read) && !strcmp(output,"PMALARM") && alarmReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxalarms,&read)==ENOENT && alarmReads==2);
    shortReport=0;
    value=17;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_supply_status=supply;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxusbsupply,&read)==ENOENT && !supplyReads);
    uid=0;
    assert(!run(nxprobe,&read) && !supplyReads && run(nxusbsupply,&write)==EPERM);
    assert(!run(nxprobe,&write) && supplyReads==1 && !chargeReads && !bclReads && !portReads);
    uid=501;
    assert(!run(nxusbsupply,&read) && !strcmp(output,"USBSUPPLY") && supplyReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxusbsupply,&read)==ENOENT && supplyReads==2);
    shortReport=0;
    value=16;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_bcl_status=bcl;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxbcl,&read)==ENOENT && !bclReads);
    uid=0;
    assert(!run(nxprobe,&read) && !bclReads && run(nxbcl,&write)==EPERM);
    assert(!run(nxprobe,&write) && bclReads==1 && !adcReads && !chargeReads && !socReads);
    uid=501;
    assert(!run(nxbcl,&read) && !strcmp(output,"BCL") && bclReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxbcl,&read)==ENOENT && bclReads==2);
    shortReport=0;
    value=15;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_soc_status=soc;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxsoc,&read)==ENOENT && !socReads);
    uid=0;
    assert(!run(nxprobe,&read) && !socReads && run(nxsoc,&write)==EPERM);
    assert(!run(nxprobe,&write) && socReads==1 && !adcReads && !portReads);
    uid=501;
    assert(!run(nxsoc,&read) && !strcmp(output,"SOC") && socReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxsoc,&read)==ENOENT && socReads==2);
    shortReport=0;
    value=14;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_adc_status=adc;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxadc,&read)==ENOENT && !adcReads);
    uid=0;
    assert(!run(nxprobe,&read) && !adcReads && run(nxadc,&write)==EPERM);
    assert(!run(nxprobe,&write) && adcReads==1 && !busReads && !tempReads && !chargeReads);
    uid=501;
    assert(!run(nxadc,&read) && !strcmp(output,"ADC") && adcReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxadc,&read)==ENOENT && adcReads==2);
    shortReport=0;
    value=13;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_buses_status=buses;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxbuses,&read)==ENOENT && !busReads);
    uid=0;
    assert(!run(nxprobe,&read) && !busReads && run(nxbuses,&write)==EPERM);
    assert(!run(nxprobe,&write) && busReads==1 && !dpReads && !accessoryReads && !portReads);
    uid=501;
    assert(!run(nxbuses,&read) && !strcmp(output,"BUSES") && busReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxbuses,&read)==ENOENT && busReads==2);
    shortReport=0;
    value=12;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_dp_switch_status=dp_switch;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxdpsw,&read)==ENOENT && !dpReads);
    uid=0;
    assert(!run(nxprobe,&read) && !dpReads && run(nxdpsw,&write)==EPERM);
    assert(!run(nxprobe,&write) && dpReads==1 && !accessoryReads && !portReads);
    uid=501;
    assert(!run(nxdpsw,&read) && !strcmp(output,"DPSW") && dpReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxdpsw,&read)==ENOENT && dpReads==2);
    shortReport=0;
    value=11;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_accessory_status=accessory;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxaccessory,&read)==ENOENT && !accessoryReads);
    uid=0;
    assert(!run(nxprobe,&read) && !accessoryReads && run(nxaccessory,&write)==EPERM);
    assert(!run(nxprobe,&write) && accessoryReads==1 && !btReads && !gameReads);
    uid=501;
    assert(!run(nxaccessory,&read) && !strcmp(output,"ACCESSORY") && accessoryReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxaccessory,&read)==ENOENT && accessoryReads==2);
    shortReport=0;
    value=10;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbt,&read)==ENOTSUP);
    nx_bt_audit_snapshot=bt_snapshot;
    nx_bt_audit_status=bt_status;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxbt,&read)==ENOENT && !btReads);
    uid=0;
    assert(!run(nxprobe,&read) && !btReads && run(nxbt,&write)==EPERM);
    assert(!run(nxprobe,&write) && btReads==1 && !audioReads && !chargeReads);
    uid=501;
    assert(!run(nxbt,&read) && !strcmp(output,"busy") && btReads==1);
    btDone=1;
    assert(!run(nxbt,&read) && !strcmp(output,"done") && btReads==1);
    shortReport=512;
    assert(run(nxbt,&read)==EOVERFLOW && btReads==1);
    uid=0;
    shortReport=0;
    value=9;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_audio_status=audio;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxaudio,&read)==ENOENT && !audioReads);
    uid=0;
    assert(!run(nxprobe,&read) && !audioReads && run(nxaudio,&write)==EPERM);
    assert(!run(nxprobe,&write) && audioReads==1 && !chargeReads && !adspReads);
    uid=501;
    assert(!run(nxaudio,&read) && !strcmp(output,"AUDIO") && audioReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxaudio,&read)==ENOENT && audioReads==2);
    shortReport=0;
    value=8;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_charge_status=charge;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxcharge,&read)==ENOENT && !chargeReads);
    uid=0;
    assert(!run(nxprobe,&read) && !chargeReads && run(nxcharge,&write)==EPERM);
    assert(!run(nxprobe,&write) && chargeReads==1 && !portReads);
    assert(!run(nxcharge,&read) && !strcmp(output,"SCPQ") && chargeReads==1);
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxcharge,&read)==ENOENT && chargeReads==2);
    shortReport=0;
    value=7;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_pdc_status=pdc;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxpdc6,&read)==ENOENT && !pdcReads);
    uid=0;
    assert(!run(nxprobe,&read) && !pdcReads && run(nxpdc6,&write)==EPERM);
    assert(!run(nxprobe,&write) && pdcReads==1 && !adspReads);
    assert(!run(nxpdc6,&read) && !strcmp(output,"PDC6") && pdcReads==1);
    shortReport=-ENOTSUP;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxpdc6,&read)==ENOENT && pdcReads==2);
    shortReport=0;
    value=6;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_game_status=game;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxgame,&read)==ENOENT && !gameReads);
    uid=0;
    assert(!run(nxprobe,&read) && !gameReads && run(nxgame,&write)==EPERM);
    assert(!run(nxprobe,&write) && gameReads==1);
    uid=501;
    assert(!run(nxgame,&read) && !strcmp(output,"GAME") && gameReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxgame,&read)==ENOENT && gameReads==2);
    shortReport=0;
    value=5;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_adsp_status=adsp;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxadsp,&read)==ENOENT && !adspReads);
    uid=0;
    assert(!run(nxprobe,&read) && !adspReads);
    assert(!run(nxprobe,&write) && adspReads==1);
    assert(!run(nxadsp,&read) && !strcmp(output,"ADSP") && adspReads==1);
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxadsp,&read)==ENOENT && adspReads==2);
    shortReport=0;
    value=4;
    assert(run(nxprobe,&write)==ENOTSUP && run(nxbright,&write)==EINVAL);
    nx_fan_status=fan;
    uid=501;
    assert(run(nxprobe,&write)==EPERM && run(nxfan,&read)==ENOENT);
    assert(!run(nxprobe,&read) && !fanReads);
    uid=0;
    assert(!run(nxprobe,&write) && fanReads==1 && run(nxfan,&write)==EPERM);
    assert(!run(nxfan,&read) && !strcmp(output,"FAN") && fanReads==1);
    assert(run(nxtemp,&read)==ENOENT && !tempReads && !panelReads && !portReads);
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxfan,&read)==ENOENT && fanReads==2);
    shortReport=0;
    value=3;
    assert(run(nxprobe,&write)==ENOTSUP);
    nx_tsens_status=temp;
    assert(run(nxtemp,&write)==EPERM && run(nxtemp,&read)==ENOENT);
    uid=501;
    assert(run(nxprobe,&write)==EPERM && !tempReads);
    uid=0;
    assert(!run(nxprobe,&read) && !tempReads);
    nx_hw_busy=1;
    assert(run(nxprobe,&write)==EBUSY && !tempReads);
    nx_hw_busy=0;
    assert(!run(nxprobe,&write) && tempReads==1);
    uid=501;
    assert(!run(nxtemp,&read) && !strcmp(output,"TSENS") && tempReads==1);
    uid=0;
    shortReport=-EBUSY;
    assert(run(nxprobe,&write)==EBUSY && run(nxtemp,&read)==ENOENT);
    shortReport=-ENOTSUP;
    assert(run(nxprobe,&write)==ENOTSUP);
    shortReport=NX_REPORT_SIZE;
    assert(run(nxprobe,&write)==EIO && run(nxtemp,&read)==ENOENT);
    shortReport=0;
    assert(!run(nxprobe,&write));
    value=1;
    nx_hw_busy=1;
    assert(run(nxprobe,&write)==EBUSY && run(nxbright,&write)==EBUSY);
    nx_hw_busy=0;
    assert(!steps && !panelReads && !portReads);
    assert(!run(nxprobe,&write) && !run(nxpanel,&read) && !strcmp(output,"DSI0"));
    value=2;
    assert(!run(nxprobe,&write) && !run(nxtypec,&read) && !strcmp(output,"TypeC"));
    assert(!steps && panelReads==1 && portReads==1);
    for (value=-1;value<=1;value++) {
        assert(!run(nxbright,&write) && direction==value);
        assert(!run(nxbright,&read));
    }
    assert(steps==3 && panelReads==4 && portReads==1);
    value=1;
    assert(run(nxbright_delta,&write)==ENOTSUP && !run(nxbright_delta,&read));
    nx_panel_delta=step;
    uid=501;
    assert(run(nxbright_delta,&write)==EPERM);
    uid=0;
    write.copy_error=EFAULT;
    assert(run(nxbright_delta,&write)==EFAULT);
    write.copy_error=0;
    nx_hw_busy=1;
    assert(run(nxbright_delta,&write)==EBUSY);
    nx_hw_busy=0;
    assert(steps==3);
    for (value=-33;value<=33;value++) {
        if (!value || value==-33 || value==33) assert(run(nxbright_delta,&write)==EINVAL);
        else assert(!run(nxbright_delta,&write) && direction==value);
    }
    assert(steps==67 && portReads==1 && panelReads==68);
    stepRc=ETIMEDOUT; value=0;
    assert(run(nxbright,&write)==ETIMEDOUT);
    assert(!run(nxpanel,&read) && !strcmp(output,"DSI0"));
    value=1; shortReport=NX_REPORT_SIZE;
    assert(run(nxprobe,&write)==EIO && run(nxpanel,&read)==ENOENT);
    assert(!run(nxtypec,&read) && !strcmp(output,"TypeC"));
    assert(!run(nxtemp,&read) && !strcmp(output,"TSENS"));
    const uint64_t gen=nx_hw_generation;
    assert(gen && !nx_hw_busy && !run(nxcache,&read) && strstr(output,"age_ms=na/0/0/"));
    ticks=2056000999ull;
    assert(!run(nxcache,&read) && strstr(output,"age_ms=na/2056/2056/") && nx_hw_generation==gen);
    value=2; shortReport=0;
    assert(!run(nxprobe,&write) && nx_hw_generation==gen+1);
    assert(!run(nxcache,&read) && strstr(output,"age_ms=na/0/2056/"));
    --ticks;
    assert(run(nxcache,&read)==EIO && !nx_hw_busy);
    ticks=UINT64_MAX;
    assert(!run(nxcache,&read) && strstr(output,"age_ms=na/18446744071653/18446744073709/"));
    value=3; shortReport=-EIO;
    assert(run(nxprobe,&write)==EIO && nx_hw_generation==gen+2);
    assert(!run(nxcache,&read) && strstr(output,"age_ms=na/18446744071653/na/"));
    read.copy_error=EFAULT;
    assert(run(nxcache,&read)==EFAULT && nx_hw_generation==gen+2);
    assert(!nx_hw_busy);
    return 0;
}
