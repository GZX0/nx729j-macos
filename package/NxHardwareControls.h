// SPDX-License-Identifier: MIT
// Included by BootDiagExport.c. No probing on boot, sysctl -a, a size query,
// a failed copyin/out, or an unprivileged request. Reads are cached only.
#pragma once
#include "NxSensorRequest.h"

enum { NX_PANEL_READ = 1, NX_PORT_READ = 2, NX_TSENS_READ = 3, NX_FAN_READ = 4,
       NX_ADSP_READ = 5, NX_GAME_READ = 6, NX_PDC_READ = 7, NX_CHARGE_READ = 8,
       NX_AUDIO_READ = 9, NX_BT_READ = 10, NX_ACCESSORY_READ = 11,
       NX_DP_SWITCH_READ = 12, NX_BUSES_READ = 13, NX_ADC_READ = 14, NX_SOC_READ = 15,
       NX_BCL_READ = 16, NX_SUPPLY_READ = 17, NX_ALARM_READ = 18, NX_LAST_READ = NX_ALARM_READ,
       NX_DBV_STEP, NX_DBV_DELTA, NX_REPORT_SIZE = 512 };
static char nx_hw_report[NX_LAST_READ][NX_REPORT_SIZE];
static unsigned nx_hw_busy;
// Bind only the physical two-contact switch. Reading the flag does not
// touch TLMM. Enabling never supplies a direction or a synthetic key.
static int nx_game_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  if (!nx_game_keys) return ENOTSUP;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof(int)) return EINVAL;
  int value=nx_game_keys(-1);
  if (value<0) return -value;
  const int error=sysctl_handle_int(oidp,&value,0,req);
  if (error || !req->newptr) return error;
  if (value!=0 && value!=1) return EINVAL;
  const int rc=nx_game_keys(value);
  return rc<0?-rc:rc;
}
static const char d_nx_game_keys[] BDE_DC = "NX729J physical switch F18 up / F19 down, opt in for this boot";
SYSCTL_PROC(_kern, OID_AUTO, nxgamekeys, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_game_action, "I", d_nx_game_keys);
// One generation for the synchronous manual cache. A failed attempt
// invalidates its old slot and must also advance the generation. The
// asynchronous Bluetooth audit has an independent snapshot and no age.
static uint64_t nx_hw_generation, nx_hw_started[NX_LAST_READ];

// Separate, historical pre-claim observation. It must never masquerade
// as current supply telemetry or renumber the 18 existing probe slots.
static char nx_rails_cache[NX_REPORT_SIZE];
static int nx_rails_sample SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value = 0;
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen != sizeof value) return EINVAL;
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (value != 1) return EINVAL;
  if (!nx_usb_rails_status) return ENOTSUP;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  nx_rails_cache[0] = 0;
  const int n = nx_usb_rails_status(nx_rails_cache, NX_REPORT_SIZE);
  const int ok = n > 0 && n < NX_REPORT_SIZE;
  nx_rails_cache[ok ? n : 0] = 0;
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  if (n == -EBUSY || n == -ENOTSUP || n == -EINVAL || n == -EOVERFLOW) return -n;
  return ok ? 0 : EIO;
}
static int nx_rails_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  char text[NX_REPORT_SIZE];
  const size_t n = strlcpy(text, nx_rails_cache, sizeof text);
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  if (!n || n >= sizeof text) return ENOENT;
  return SYSCTL_OUT(req, text, n+1);
}
static const char d_nx_rails_sample[] BDE_DC = "One pre-claim eUSB2 shared rail observation, write 1";
static const char d_nx_rails_cache[] BDE_DC = "Cached L15B and S6G selectors, not an ownership grant";
SYSCTL_PROC(_kern, OID_AUTO, nxusbrails_sample, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_rails_sample, "I", d_nx_rails_sample);
SYSCTL_PROC(_kern, OID_AUTO, nxusbrails, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_rails_snapshot, "A", d_nx_rails_cache);

// Keep the original nxprobe numbering / nxcache age ABI. Never return
// the previous EPSS reading as the result of a failed measurement.
static char nx_epss_cache[416];
static uint64_t nx_epss_generation, nx_epss_started;
static int nx_epss_sample SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int error=sysctl_handle_int(oidp,&value,0,req);
  if (error || !req->newptr) return error;
  if (value!=1) return EINVAL;
  if (!nx_epss_status) return ENOTSUP;
  if (__atomic_exchange_n(&nx_hw_busy,1u,__ATOMIC_ACQUIRE)) return EBUSY;
  nx_epss_cache[0]=0;
  int rc=EOVERFLOW;
  if (nx_epss_generation!=UINT64_MAX) {
    ++nx_epss_generation;
    nx_epss_started=mach_continuous_time();
    const int n=nx_epss_status(nx_epss_cache,sizeof nx_epss_cache);
    const int ok=n>0 && (size_t)n<sizeof nx_epss_cache && !nx_epss_cache[n];
    if (!ok) nx_epss_cache[0]=0;
    rc=ok ? 0 : n==-EBUSY || n==-ENOTSUP || n==-EINVAL || n==-EOVERFLOW ? -n : EIO;
  }
  __atomic_store_n(&nx_hw_busy,0u,__ATOMIC_RELEASE);
  return rc;
}
static int nx_epss_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (__atomic_exchange_n(&nx_hw_busy,1u,__ATOMIC_ACQUIRE)) return EBUSY;
  const uint64_t now=mach_continuous_time(),start=nx_epss_started,generation=nx_epss_generation;
  char body[sizeof nx_epss_cache];
  const size_t bytes=strlcpy(body,nx_epss_cache,sizeof body);
  __atomic_store_n(&nx_hw_busy,0u,__ATOMIC_RELEASE);
  if (!bytes || bytes>=sizeof body) return ENOENT;
  if (now<start) return EIO;
  uint64_t ns=0;
  absolutetime_to_nanoseconds(now-start,&ns);
  char text[NX_REPORT_SIZE];
  static const char format[] BDE_DC="gen=%llu age_ms=%llu %s";
  const int n=snprintf(text,sizeof text,format,(unsigned long long)generation,
                       (unsigned long long)(ns/1000000u),body);
  if (n<=0 || (size_t)n>=sizeof text) return EOVERFLOW;
  return SYSCTL_OUT(req,text,(size_t)n+1);
}
static const char d_nx_epss_sample[] BDE_DC="NX729J sample EPSS and TSENS once, 1 only, no votes";
static const char d_nx_epss_cache[] BDE_DC="NX729J three CPU domains, requested kHz and LMh feedback, zeros unavailable";
SYSCTL_PROC(_kern, OID_AUTO, nxepss_sample, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_epss_sample, "I", d_nx_epss_sample);
SYSCTL_PROC(_kern, OID_AUTO, nxepss, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_epss_snapshot, "A", d_nx_epss_cache);

// Independent of nxprobe. A read can only retrieve a cached report.
static int nx_qup_start SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int which=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof which) return EINVAL;
  const int e=sysctl_handle_int(oidp,&which,0,req);
  if (e || !req->newptr) return e;
  if (which<1 || which>11) return EINVAL;
  if (!nx_qup_submit || !nx_qup_snapshot) return ENOTSUP;
  const int rc=nx_qup_submit((unsigned)which);
  return rc<0?-rc:rc;
}
static int nx_qup_read SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (!nx_qup_snapshot) return ENOTSUP;
  char result[NX_REPORT_SIZE]={0};
  const int n=nx_qup_snapshot(result,sizeof result);
  if (n<0) return -n;
  if (!n || n>=NX_REPORT_SIZE || result[n]) return EOVERFLOW;
  return SYSCTL_OUT(req,result,(size_t)n+1);
}
static const char d_nx_qup_start[] BDE_DC="NX729J 1 UART14, 2 SE8, 3-5 I2C hub engines, 6 isolated UART loopback, 7-11 fixed peripheral reads";
static const char d_nx_qup[] BDE_DC="NX729J cached QUP result, no address or data access";
SYSCTL_PROC(_kern, OID_AUTO, nxqup_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_qup_start, "I", d_nx_qup_start);
SYSCTL_PROC(_kern, OID_AUTO, nxqup, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_qup_read, "A", d_nx_qup);

// Independent of nxprobe. Writing 1 requests one measurement, never a
// desired AC value. Do not hold the hardware lease across user copyout.
static int nx_ac_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  if (!nx_ac_sync) return ENOTSUP;
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen != sizeof(int)) return EINVAL;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  int value = nx_ac_sync(0);
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (value != 1) return EINVAL;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  const int rc = nx_ac_sync(1);
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  return rc < 0 ? -rc : rc;
}
static const char d_nx_ac[] BDE_DC = "NX729J external input (-1 unknown, 0 battery, 1 USB). Write 1 to sample once";
SYSCTL_PROC(_kern, OID_AUTO, nxacsync, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_ac_action, "I", d_nx_ac);

static int nx_hw_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  int value = 0;
  if (req->newptr && req->newlen != sizeof value) return EINVAL;
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  int (*apply)(int) = NULL;
  if (arg2 == NX_DBV_DELTA) {
    if (!value || value < -32 || value > 32) return EINVAL;
    if (!nx_panel_delta || !nx_panel_status) return ENOTSUP;
    apply = nx_panel_delta;
  } else if (arg2 == NX_DBV_STEP) {
    if (value < -1 || value > 1) return EINVAL;
    if (!nx_panel_step || !nx_panel_status) return ENOTSUP;
    apply = nx_panel_step;
  } else if (value < NX_PANEL_READ || value > NX_LAST_READ) return EINVAL;
  const int which = apply ? NX_PANEL_READ : value;
  int (*const readers[])(char *, unsigned) = {nx_panel_status, nx_port_status, nx_tsens_status,
                                              nx_fan_status, nx_adsp_status, nx_game_status, nx_pdc_status,
                                              nx_charge_status, nx_audio_status, nx_bt_audit_status,
                                              nx_accessory_status, nx_dp_switch_status, nx_buses_status,
                                              nx_adc_status, nx_soc_status, nx_bcl_status, nx_supply_status,
                                              nx_alarm_status};
  _Static_assert(sizeof readers / sizeof *readers == NX_LAST_READ, "probe dispatch mismatch");
  int (*sample)(char *, unsigned) = readers[which - 1];
  if (!sample) return ENOTSUP;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  char *text = nx_hw_report[which - 1];
  text[0] = 0;
  if (which != NX_BT_READ) {
    ++nx_hw_generation;
    nx_hw_started[which - 1] = mach_continuous_time();
  }
  const int rc = apply ? apply(value) : 0;
  const int n = sample(text, NX_REPORT_SIZE);
  const int ok = n > 0 && n < NX_REPORT_SIZE;
  text[ok ? n : 0] = 0;
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  if (rc) return rc;
  if (which >= NX_TSENS_READ &&
      (n == -EBUSY || n == -ENOTSUP || n == -EINVAL || n == -EOVERFLOW)) return -n;
  return ok ? 0 : EIO;
}

static int nx_hw_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1)
  if (req->newptr) return EPERM;
  if (arg2 < NX_PANEL_READ || arg2 > NX_LAST_READ) return EINVAL;
  if (arg2 == NX_BT_READ) {
    // Only the root request can submit a read. Fetching a result never
    // dispatches a thread or locks out other probes while FAT is active.
    if (!nx_bt_audit_snapshot) return ENOTSUP;
    char result[NX_REPORT_SIZE] = {0};
    const int n = nx_bt_audit_snapshot(result, sizeof result);
    if (n == -ENOENT || n == -EBUSY || n == -ENOTSUP) return -n;
    if (n <= 0 || n >= NX_REPORT_SIZE || result[n]) return EOVERFLOW;
    return SYSCTL_OUT(req, result, (size_t)n+1);
  }
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  char text[NX_REPORT_SIZE];
  const size_t n = strlcpy(text, nx_hw_report[arg2 - 1], sizeof text);
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  if (!n || n >= sizeof text) return ENOENT;
  return SYSCTL_OUT(req, text, n + 1);
}

// Includes suspend. Age is measured from the start of the request, not
// from the moment the formatted result was published. No reader dispatch.
static int nx_hw_ages SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  const uint64_t now = mach_continuous_time(), generation = nx_hw_generation;
  uint64_t started[NX_LAST_READ];
  unsigned present = 0;
  _Static_assert(NX_LAST_READ < 32, "cache bitmap size");
  for (unsigned i = 0; i < NX_LAST_READ; ++i) {
    started[i] = nx_hw_started[i];
    if (i+1 != NX_BT_READ && nx_hw_report[i][0]) present |= 1u<<i;
  }
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  char text[NX_REPORT_SIZE];
  static const char header[] BDE_DC = "cache=1 gen=%llu age_ms=";
  static const char age[] BDE_DC = "%s%llu";
  static const char missing[] BDE_DC = "%sna";
  int n = snprintf(text, sizeof text, header, (unsigned long long)generation);
  if (n <= 0 || (size_t)n >= sizeof text) return EOVERFLOW;
  size_t at = (size_t)n;
  for (unsigned i = 0; i < NX_LAST_READ; ++i) {
    if (present & (1u<<i)) {
      if (started[i] > now) return EIO;
      uint64_t ns = 0;
      absolutetime_to_nanoseconds(now-started[i], &ns);
      n = snprintf(text+at, sizeof text-at, age, i ? "/" : "", (unsigned long long)(ns/1000000u));
    } else {
      n = snprintf(text+at, sizeof text-at, missing, i ? "/" : "");
    }
    if (n <= 0 || (size_t)n >= sizeof text-at) return EOVERFLOW;
    at += (size_t)n;
  }
  return SYSCTL_OUT(req, text, at+1);
}
static const char d_nx_cache[] BDE_DC = "NX729J manual cache generation and ages in nxprobe order, no reads of hardware";
SYSCTL_PROC(_kern, OID_AUTO, nxcache, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_hw_ages, "A", d_nx_cache);

// Read only a snapshot from the existing PMIC client. Do not arm ADSP,
// subscribe to notifications, instruct the mux or send a GLINK command.
static int nx_altmode_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (!nx_altmode_text) return ENOTSUP;
  char text[NX_REPORT_SIZE];
  const int n = nx_altmode_text(text, sizeof text);
  if (n <= 0 || (size_t)n >= sizeof text) return EOVERFLOW;
  text[n] = 0;
  return SYSCTL_OUT(req, text, (size_t)n + 1);
}

static int nx_connector_query SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen != sizeof(int)) return EINVAL;
  int value = 0;
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (arg2 == 15) {
    if (value<1) return EINVAL;
    if (!nx_pan_refresh_submit) return ENOTSUP;
    const int rc=nx_pan_refresh_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (arg2 == 14) {
    if (value!=1 && value!=2) return EINVAL;
    if (!nx_domain_submit) return ENOTSUP;
    const int rc=nx_domain_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (arg2 == 5) {
    if (value<1 || value>8) return EINVAL;
    if (!nx_power_sensor_submit) return ENOTSUP;
    const int rc = nx_power_sensor_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (arg2 == 4) {
    if (!nx_trial_request_valid((unsigned)value)) return EINVAL;
    if (!nx_trial_submit) return ENOTSUP;
    const int rc = nx_trial_submit((unsigned)value);
    return rc < 0 ? -rc : rc;
  }
  if (value != 1) return EINVAL;
  int (*submit)(void) = arg2 == 3 ? nx_sensors_submit :
                        arg2 == 2 ? nx_pan_submit : arg2 == 1 ? nx_usb_input_submit :
                        arg2 == 0 ? nx_ucsi_submit : NULL;
  if (!submit) return ENOTSUP;
  const int rc = submit();
  return rc < 0 ? -rc : rc;
}
static int nx_connector_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1)
  if (req->newptr) return EPERM;
  int (*snapshot)(char *, size_t) = arg2 == 24 ? nx_host_rails_text :
                                     arg2 == 23 ? nx_replug_text : arg2 == 22 ? nx_pc_text :
                                     arg2 == 21 ? nx_park_text : arg2 == 20 ? nx_desk_text :
                                     arg2 == 19 ? nx_scan_text : arg2 == 18 ? nx_chart_text :
                                     arg2 == 17 ? nx_rbr_text : arg2 == 16 ? nx_aux_text :
                                     arg2 == 15 ? nx_pan_refresh_text :
                                     arg2 == 14 ? nx_domains_text :
                                     arg2 == 13 ? nx_hid_watch_text :
                                     arg2 == 12 ? nx_hid_diag_text : arg2 == 11 ? nx_host_audit_text :
                                     arg2 == 10 ? nx_pd_contract_text :
                                     arg2 == 9 ? nx_pan_cause_text : arg2 == 8 ? nx_host_text :
                                     arg2 == 7 ? nx_ucsi_events_text : arg2 == 6 ? nx_pan_rx_text :
                                     arg2 == 5 ? nx_power_sensor_text :
                                     arg2 == 4 ? nx_trial_text : arg2 == 3 ? nx_sensors_text :
                                     arg2 == 2 ? nx_pan_text : arg2 == 1 ? nx_usb_input_text :
                                     arg2 == 0 ? nx_ucsi_text : NULL;
  if (!snapshot) return ENOTSUP;
  char text[NX_REPORT_SIZE];
  const int n = snapshot(text, sizeof text);
  if (n <= 0 || (size_t)n >= sizeof text) return EOVERFLOW;
  text[n] = 0;
  return SYSCTL_OUT(req, text, (size_t)n + 1);
}
static const char d_nx_query[] BDE_DC = "NX729J manual UCSI GET_CONNECTOR_STATUS on a live PMIC channel";
// Explicit current connector generation, never a boolean toggle. No
// controller or worker access during sysctl enumeration or size queries.
static int nx_host_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2) return EINVAL;
  int (*submit)(unsigned)=arg2==1 ? nx_hid_submit : arg2==0 ? nx_host_submit : NULL;
  if (!submit || !nx_host_text) return ENOTSUP;
  const int rc=submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
// Start the DWC3 worker only after the desktop has settled. The normal boot
// profile keeps usb=0, so UFS and WCN never touch this controller in early
// boot. This root-only entry hands a fresh UCSI/CC grant to the deferred
// worker and may be retried after a different dock is attached.
static int nx_usb_start_action SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value!=1) return EINVAL;
  if (!sheng_usb_start) return ENOTSUP;
  const int rc=sheng_usb_start();
  return rc<0 ? -rc : rc;
}
static const char d_nx_usb_start[] BDE_DC = "NX729J deferred DWC3 start after desktop and fresh UCSI grant";
SYSCTL_PROC(_kern, OID_AUTO, nxusb_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_usb_start_action, "I", d_nx_usb_start);
static int nx_host_rearm_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2) return EINVAL;
  if (!nx_host_rearm || !nx_host_text) return ENOTSUP;
  const int rc=nx_host_rearm((unsigned)value);
  return rc<0?-rc:rc;
}
static const char d_nx_host_rearm[] BDE_DC = "NX729J retire a pre-DMA rejection by exact generation, no restart";
SYSCTL_PROC(_kern, OID_AUTO, nxhost_rearm, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_host_rearm_action, "I", d_nx_host_rearm);
// This path may only reuse an existing, verified halted USB2 host. It
// can never retire the host, create a new domain or perform a role switch.
static inline __attribute__((always_inline)) int nx_replug_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if ((unsigned)arg2>1u || value<(arg2?4:3)) return EINVAL;
  if (!nx_replug_check_submit || !nx_replug_submit || !nx_replug_text ||
      !nx_hid_watch_submit || !nx_hid_watch_text || !nx_host_text) return ENOTSUP;
  const int rc=arg2 ? nx_replug_submit((unsigned)value) : nx_replug_check_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_replug_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_replug_request(oidp,arg1,0,req);
}
static int nx_replug_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_replug_request(oidp,arg1,1,req);
}
static const char d_nx_replug_check[] BDE_DC = "NX729J inspect a stopped private USB2 ring";
static const char d_nx_replug_start[] BDE_DC = "NX729J reset only the matched USB2 host and restart input";
static const char d_nx_replug_result[] BDE_DC = "NX729J USB2 input restart status";
SYSCTL_PROC(_kern, OID_AUTO, nxreplug_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_replug_check_action, "I", d_nx_replug_check);
SYSCTL_PROC(_kern, OID_AUTO, nxreplug_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_replug_action, "I", d_nx_replug_start);
SYSCTL_PROC(_kern, OID_AUTO, nxreplug, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 23,
            nx_connector_snapshot, "A", d_nx_replug_result);
// Native IOUSBHostFamily and the private HID sink are mutually exclusive.
// A new generation must be armed first. Status has no live hardware path.
static inline __attribute__((always_inline)) int nx_native_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<3) return EINVAL;
  if (!nx_native_text || !nx_hid_watch_submit || !nx_hid_watch_text || !nx_host_text) return ENOTSUP;
  if (arg2) {
    if (!nx_native_outlet_submit || !nx_hid_diag_text) return ENOTSUP;
    const int rc=nx_native_outlet_submit((unsigned)value);
    return rc<0?-rc:rc;
  }
  if (!nx_native_submit) return ENOTSUP;
  const int rc=nx_native_submit((unsigned)value);
  return rc<0?-rc:rc;
}
static int nx_native_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_native_request(oidp,arg1,0,req);
}
static int nx_native_outlet_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_native_request(oidp,arg1,1,req);
}
static int nx_native_read SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (!nx_native_text) return ENOTSUP;
  char text[768]={0};
  const int n=nx_native_text(text,sizeof text);
  if (n<0) return -n;
  if (!n || (size_t)n>=sizeof text || text[n]) return EOVERFLOW;
  return SYSCTL_OUT(req,text,(size_t)n+1);
}
static const char d_nx_native_start[] BDE_DC="NX729J physical USB2 hub and HID on IOUSBHostFamily after audit and arm";
static const char d_nx_native[] BDE_DC="NX729J cached host family requests without HID payloads";
SYSCTL_PROC(_kern, OID_AUTO, nxnative_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_native_action, "I", d_nx_native_start);
static const char d_nx_native_outlets[] BDE_DC="NX729J native USB2 HID with explicit protected external port power";
SYSCTL_PROC(_kern, OID_AUTO, nxnative_outlets, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_native_outlet_action, "I", d_nx_native_outlets);
SYSCTL_PROC(_kern, OID_AUTO, nxnative, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_native_read, "A", d_nx_native);
static int nx_hid_outlet_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2) return EINVAL;
  if (!nx_hid_outlet_submit || !nx_host_text || !nx_hid_diag_text) return ENOTSUP;
  const int rc=nx_hid_outlet_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static const char d_nx_hid_outlet[] BDE_DC = "NX729J USB2 HID with individual protected external hub port switches";
SYSCTL_PROC(_kern, OID_AUTO, nxhid_outlets, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_hid_outlet_action, "I", d_nx_hid_outlet);
static int nx_hid_watch_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<0 || value==1) return EINVAL;
  if (!nx_hid_watch_submit || !nx_hid_watch_text || !nx_hid_submit || !nx_host_text) return ENOTSUP;
  const int rc=nx_hid_watch_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static const char d_nx_hid_keep[] BDE_DC = "NX729J arm long HID for this measured generation or zero to stop";
static const char d_nx_hid_watch[] BDE_DC = "NX729J cached USB2 HID renewal state without payloads";
SYSCTL_PROC(_kern, OID_AUTO, nxhid_keep, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_hid_watch_action, "I", d_nx_hid_keep);
SYSCTL_PROC(_kern, OID_AUTO, nxhid_watch, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 13,
            nx_connector_snapshot, "A", d_nx_hid_watch);
static const char d_nx_host[] BDE_DC = "NX729J cached powered-hub xHC result, no hotplug action";
static const char d_nx_host_start[] BDE_DC = "NX729J USB2 powered-hub enumeration by fresh UCSI generation";
static const char d_nx_hid_start[] BDE_DC = "NX729J bounded USB2 HID test after an independent port audit";
static const char d_nx_hid_diag[] BDE_DC = "NX729J cached USB2 port and hub status without input payloads";
SYSCTL_PROC(_kern, OID_AUTO, nxhid_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 12,
            nx_connector_snapshot, "A", d_nx_hid_diag);
SYSCTL_PROC(_kern, OID_AUTO, nxhid_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_host_action, "I", d_nx_hid_start);
SYSCTL_PROC(_kern, OID_AUTO, nxhost_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_host_action, "I", d_nx_host_start);
SYSCTL_PROC(_kern, OID_AUTO, nxhost, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 8,
            nx_connector_snapshot, "A", d_nx_host);
// Separate entry point. A missing audit provider must never fall back to
// the host controller, even for the same valid connector generation.
static int nx_host_audit_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2) return EINVAL;
  if (!nx_host_audit_submit || !nx_host_audit_text) return ENOTSUP;
  const int rc=nx_host_audit_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
// Distinct weak call target. A missing display provider must never
// fall back to an audit which could grant a later HID operation.
static int nx_screen_audit_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2) return EINVAL;
  if (!nx_screen_audit_submit || !nx_host_audit_text) return ENOTSUP;
  const int rc=nx_screen_audit_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
// An assigned screen is not an idle dock. Neither the generic HID path nor a
// telemetry request may ever enter this path. Require the complete pair
// of providers and both result readers, even for the non-writing check.
static inline __attribute__((always_inline)) int nx_screen_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2 || (arg2!=0 && arg2!=1)) return EINVAL;
  if (!nx_screen_check_submit || !nx_screen_hid_submit || !nx_host_audit_text ||
      !nx_host_text || !nx_hid_diag_text) return ENOTSUP;
  const int rc=arg2==0 ? nx_screen_check_submit((unsigned)value) :
                         nx_screen_hid_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
// Keep two distinct call targets so preflight cannot be redirected
// to the live operation by changing an OID selector.
static int nx_screen_hid_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_screen_request(oidp,arg1,1,req);
}
static int nx_screen_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_screen_request(oidp,arg1,0,req);
}
static const char d_nx_screen_check[] BDE_DC = "NX729J powered Pin C or D HID preflight without controller writes";
static const char d_nx_screen_hid[] BDE_DC = "NX729J bounded Pin C or D USB2 HID after a matching preflight";
SYSCTL_PROC(_kern, OID_AUTO, nxscreen_hid_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_screen_check_action, "I", d_nx_screen_check);
SYSCTL_PROC(_kern, OID_AUTO, nxscreen_hid_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_screen_hid_action, "I", d_nx_screen_hid);
// Quiet one-cable display, independent USB2 only. Distinct entry points
// bind check and start to different operations at compile time.
static inline __attribute__((always_inline)) int nx_dpair_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2 || (arg2!=0 && arg2!=1)) return EINVAL;
  if (!nx_dpair_check_submit || !nx_dpair_submit || !nx_host_audit_text ||
      !nx_host_text || !nx_hid_diag_text) return ENOTSUP;
  const int rc=arg2==0 ? nx_dpair_check_submit((unsigned)value) : nx_dpair_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_dpair_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_dpair_request(oidp,arg1,0,req);
}
static int nx_dpair_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_dpair_request(oidp,arg1,1,req);
}
static const char d_nx_dpair_check[] BDE_DC = "NX729J quiet display USB2 pair preflight without controller writes";
static const char d_nx_dpair[] BDE_DC = "NX729J bounded USB2 pair HID with independent PD and CC confirmation";
SYSCTL_PROC(_kern, OID_AUTO, nxdpair_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_dpair_check_action, "I", d_nx_dpair_check);
SYSCTL_PROC(_kern, OID_AUTO, nxdpair_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_dpair_action, "I", d_nx_dpair);
// Two separate operation targets. An older or partially linked kernel
// must not dispatch an AUX request to an xHC or tablet fallback.
static inline __attribute__((always_inline)) int nx_aux_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<3 || (arg2!=0 && arg2!=1)) return EINVAL;
  if (!nx_aux_check_submit || !nx_aux_submit || !nx_aux_text) return ENOTSUP;
  const int rc=arg2==0 ? nx_aux_check_submit((unsigned)value) : nx_aux_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_aux_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_aux_request(oidp,arg1,0,req);
}
static int nx_aux_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_aux_request(oidp,arg1,1,req);
}
static const char d_nx_aux_check[] BDE_DC = "NX729J passive DPTX0 resources and Pin C/D measurement";
static const char d_nx_aux[] BDE_DC = "NX729J bounded DPTX0 receiver discovery on a confirmed second measurement";
static const char d_nx_aux_result[] BDE_DC = "NX729J last DPTX0 observation, no user EDID or sink serial";
SYSCTL_PROC(_kern, OID_AUTO, nxaux_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_aux_check_action, "I", d_nx_aux_check);
SYSCTL_PROC(_kern, OID_AUTO, nxaux_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_aux_action, "I", d_nx_aux);
SYSCTL_PROC(_kern, OID_AUTO, nxaux, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 16,
            nx_connector_snapshot, "A", d_nx_aux_result);
// The RBR action cannot be triggered through a discovery selector.
static int nx_rbr_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<3) return EINVAL;
  if (!nx_aux_check_submit || !nx_aux_text || !nx_rbr_submit || !nx_rbr_text) return ENOTSUP;
  const int rc=nx_rbr_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static const char d_nx_train[] BDE_DC = "NX729J one Pin C/D SST DPTX0 RBR link test without video or DMA";
static const char d_nx_train_status[] BDE_DC = "NX729J DPTX0 link test and local and remote cleanup results";
SYSCTL_PROC(_kern, OID_AUTO, nxdp_train, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_rbr_action, "I", d_nx_train);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_link, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 17,
            nx_connector_snapshot, "A", d_nx_train_status);
// An independent explicit command. There is no conversion from a
// passive HPD notification or a training request to a video request.
static int nx_chart_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<3) return EINVAL;
  if (!nx_aux_check_submit || !nx_aux_text || !nx_rbr_text || !nx_chart_submit || !nx_chart_text) return ENOTSUP;
  const int rc=nx_chart_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static const char d_nx_chart[] BDE_DC = "NX729J one short DP0 hardware checkerboard on a trained Pin C/D monitor";
static const char d_nx_chart_status[] BDE_DC = "NX729J DP0 video completion and idle counters without display contents";
SYSCTL_PROC(_kern, OID_AUTO, nxdp_pattern, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_chart_action, "I", d_nx_chart);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_video, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 18,
            nx_connector_snapshot, "A", d_nx_chart_status);
static inline __attribute__((always_inline)) int nx_scan_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if ((arg2!=0 && arg2!=1) || value<2+arg2) return EINVAL;
  if (!nx_aux_text || !nx_rbr_text || !nx_chart_text || !nx_scan_text ||
      !nx_scan_check_submit || !nx_scan_submit) return ENOTSUP;
  const int rc=arg2 ? nx_scan_submit((unsigned)value) : nx_scan_check_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_scan_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_scan_request(oidp,arg1,0,req);
}
static int nx_scan_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_scan_request(oidp,arg1,1,req);
}
static const char d_nx_scan_check[] BDE_DC = "NX729J inspect idle DPU 9.0 resources and DP0 handoff";
static const char d_nx_scan[] BDE_DC = "NX729J one short private BGRA grid on DP0";
static const char d_nx_plane[] BDE_DC = "NX729J DP0 frame counter and retirement status";
SYSCTL_PROC(_kern, OID_AUTO, nxdp_scan_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_scan_check_action, "I", d_nx_scan_check);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_scan, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_scan_action, "I", d_nx_scan);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_plane, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 19,
            nx_connector_snapshot, "A", d_nx_plane);
static inline __attribute__((always_inline)) int nx_desk_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (arg2<0 || (arg2>3 && arg2!=5) || value<2+(arg2&1)) return EINVAL;
  if (!nx_aux_text || !nx_rbr_text || !nx_chart_text || !nx_scan_text || !nx_desk_text ||
      !nx_desk_stop_submit || !nx_hid_watch_text) return ENOTSUP;
  if (arg2==5) {
    if (!nx_dock_native_submit || !nx_native_text || !nx_host_text || !nx_hid_diag_text) return ENOTSUP;
    const int rc=nx_dock_native_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (arg2>=2) {
    if (!nx_dock_check_submit || !nx_dock_submit || !nx_host_text || !nx_hid_diag_text) return ENOTSUP;
    const int rc=arg2==3 ? nx_dock_submit((unsigned)value) : nx_dock_check_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (!nx_desk_check_submit || !nx_desk_submit) return ENOTSUP;
  const int rc=arg2 ? nx_desk_submit((unsigned)value) : nx_desk_check_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_desk_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_desk_request(oidp,arg1,0,req);
}
static int nx_desk_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_desk_request(oidp,arg1,1,req);
}
static int nx_dock_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_desk_request(oidp,arg1,2,req);
}
static int nx_dock_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_desk_request(oidp,arg1,3,req);
}
static int nx_dock_native_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_desk_request(oidp,arg1,5,req);
}
static int nx_desk_stop_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<3) return EINVAL;
  if (!nx_desk_stop_submit) return ENOTSUP;
  const int rc=nx_desk_stop_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static const char d_nx_desk_check[] BDE_DC = "NX729J inspect idle DPU and DP0 for one external desktop";
static const char d_nx_desk[] BDE_DC = "NX729J one monitored external IOMFB over an assigned DP0 SST link";
static const char d_nx_session[] BDE_DC = "NX729J external frame, latch and link counters without display contents";
static const char d_nx_desk_stop[] BDE_DC = "NX729J stop the active external IOMFB generation";
static const char d_nx_dock_check[] BDE_DC = "NX729J inspect DP0 and independent USB2 for a powered display hub";
static const char d_nx_dock[] BDE_DC = "NX729J one monitored DP0 desktop with USB2 hub keyboard and mouse";
SYSCTL_PROC(_kern, OID_AUTO, nxdp_hid_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2,
            nx_dock_check_action, "I", d_nx_dock_check);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_hid_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 3,
            nx_dock_action, "I", d_nx_dock);
static const char d_nx_dock_native[] BDE_DC = "NX729J one monitored DP0 desktop with native USB2 hub and HID";
SYSCTL_PROC(_kern, OID_AUTO, nxdp_native, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 5,
            nx_dock_native_action, "I", d_nx_dock_native);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_stop, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_desk_stop_action, "I", d_nx_desk_stop);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_desk_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_desk_check_action, "I", d_nx_desk_check);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_desktop, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_desk_action, "I", d_nx_desk);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_session, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 20,
            nx_connector_snapshot, "A", d_nx_session);
// The read-only result has no address/bit input. These actions only accept
// a generation, with distinct admission for inspection and for release.
static inline __attribute__((always_inline)) int nx_park_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if ((unsigned)arg2>1u || value<2+arg2) return EINVAL;
  if (!nx_park_text || !nx_host_text || !nx_park_check_submit || !nx_park_submit) return ENOTSUP;
  const int rc=arg2 ? nx_park_submit((unsigned)value) : nx_park_check_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_park_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_park_request(oidp,arg1,0,req);
}
static int nx_park_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_park_request(oidp,arg1,1,req);
}
static const char d_nx_park_check[] BDE_DC = "NX729J verify an idle USB-only PIPE and halted DWC3";
static const char d_nx_park[] BDE_DC = "NX729J release one inherited USB-only PIPE for DP with USB2";
static const char d_nx_park_result[] BDE_DC = "NX729J USB-only clock and lane release progress";
SYSCTL_PROC(_kern, OID_AUTO, nxdp_pipe_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_park_check_action, "I", d_nx_park_check);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_pipe_park, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_park_action, "I", d_nx_park);
SYSCTL_PROC(_kern, OID_AUTO, nxdp_pipe, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 21,
            nx_connector_snapshot, "A", d_nx_park_result);
// Direct PC cable on the active desktop. A read never registers a
// character node, runs a peripheral, or stops a different owner.
static inline __attribute__((always_inline)) int nx_pc_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if ((unsigned)arg2>2u || value<(arg2==0?3:4)) return EINVAL;
  if (!nx_pc_stop) return ENOTSUP;
  if (arg2!=2 && (!nx_pc_check_submit || !nx_pc_submit || !nx_pc_text ||
                  !nx_host_text || !nx_hid_watch_text)) return ENOTSUP;
  const int rc=arg2==2 ? nx_pc_stop((unsigned)value) :
               arg2==1 ? nx_pc_submit((unsigned)value) : nx_pc_check_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
// Reuse the checked PC lease, the same adjacent input samples and the
// exact-generation stop action. No ACM node is created in network mode.
static int nx_ncm_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<4) return EINVAL;
  if (!nx_ncm_submit || !nx_ncm_text || !nx_pc_check_submit || !nx_pc_text ||
      !nx_pc_stop || !nx_host_text || !nx_hid_watch_text) return ENOTSUP;
  const int rc=nx_ncm_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_ncm_read SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  if (!nx_ncm_text) return ENOTSUP;
  char text[768];
  const int n=nx_ncm_text(text,sizeof text);
  if (n<=0 || (size_t)n>=sizeof text) return EOVERFLOW;
  text[n]=0;
  return SYSCTL_OUT(req,text,(size_t)n+1);
}
static const char d_nx_ncm_start[] BDE_DC="NX729J request USB link-local CDC NCM after computer preflight";
static const char d_nx_ncm[] BDE_DC="NX729J cable Ethernet state and frame counts without contents";
SYSCTL_PROC(_kern, OID_AUTO, nxncm_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_ncm_action, "I", d_nx_ncm_start);
SYSCTL_PROC(_kern, OID_AUTO, nxncm, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_ncm_read, "A", d_nx_ncm);
static int nx_pc_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_pc_request(oidp,arg1,0,req);
}
static int nx_pc_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_pc_request(oidp,arg1,1,req);
}
static int nx_pc_stop_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_pc_request(oidp,arg1,2,req);
}
static const char d_nx_pc_check[] BDE_DC = "NX729J inspect a USB-A computer and stopped peripheral";
static const char d_nx_pc[] BDE_DC = "NX729J start foreground CDC ACM on a new computer sample";
static const char d_nx_pc_stop[] BDE_DC = "NX729J stop the active CDC ACM generation";
static const char d_nx_pc_result[] BDE_DC = "NX729J peripheral controller and channel state";
SYSCTL_PROC(_kern, OID_AUTO, nxacm_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_pc_check_action, "I", d_nx_pc_check);
SYSCTL_PROC(_kern, OID_AUTO, nxacm_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_pc_action, "I", d_nx_pc);
SYSCTL_PROC(_kern, OID_AUTO, nxacm_stop, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2,
            nx_pc_stop_action, "I", d_nx_pc_stop);
SYSCTL_PROC(_kern, OID_AUTO, nxacm, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 22,
            nx_connector_snapshot, "A", d_nx_pc_result);
// Distinct SuperSpeed admissions, no implicit switch or fallback.
static inline __attribute__((always_inline)) int nx_ss_request SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  int value=0;
  const int auth=unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen!=sizeof value) return EINVAL;
  const int err=sysctl_handle_int(oidp,&value,0,req);
  if (err || !req->newptr) return err;
  if (value<2 || (unsigned)arg2>7u) return EINVAL;
  if (arg2==6 || arg2==7) {
    if (value<4) return EINVAL;
    if (!nx_host_text || !nx_host_audit_text) return ENOTSUP;
    if (arg2==7 ? (!nx_ss_cold_read_submit || !nx_ss_cold_check_submit) :
                 (!nx_ss_read_submit || !nx_ss_check_submit)) return ENOTSUP;
    const int rc=arg2==7 ? nx_ss_cold_read_submit((unsigned)value) : nx_ss_read_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (arg2>=3) {
    if (!nx_ss_cold_check_submit || !nx_ss_cold_submit || !nx_host_audit_text ||
        !nx_host_text || (arg2==5 && (!nx_ss_cold_hid_submit || !nx_hid_diag_text))) return ENOTSUP;
    const int rc=arg2==3 ? nx_ss_cold_check_submit((unsigned)value) :
                 arg2==4 ? nx_ss_cold_submit((unsigned)value) : nx_ss_cold_hid_submit((unsigned)value);
    return rc<0 ? -rc : rc;
  }
  if (!nx_ss_check_submit || !nx_ss_submit || !nx_host_audit_text ||
      !nx_host_text) return ENOTSUP;
  if (arg2==2 && (!nx_ss_hid_submit || !nx_hid_diag_text)) return ENOTSUP;
  const int rc=arg2==2 ? nx_ss_hid_submit((unsigned)value) :
               arg2==0 ? nx_ss_check_submit((unsigned)value) : nx_ss_submit((unsigned)value);
  return rc<0 ? -rc : rc;
}
static int nx_ss_read_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,6,req);
}
static int nx_ss_cold_read_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,7,req);
}
static const char d_nx_ss_read[] BDE_DC = "NX729J read a fixed marker through one powered SuperSpeed hub";
static const char d_nx_ss_cold_read[] BDE_DC = "NX729J cold USB PHY and one SuperSpeed marker read";
SYSCTL_PROC(_kern, OID_AUTO, nxss_read, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 6,
            nx_ss_read_action, "I", d_nx_ss_read);
SYSCTL_PROC(_kern, OID_AUTO, nxss_cold_read, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 7,
            nx_ss_cold_read_action, "I", d_nx_ss_cold_read);
static int nx_ss_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,0,req);
}
static int nx_ss_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,1,req);
}
static int nx_ss_hid_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,2,req);
}
static const char d_nx_ss_hid[] BDE_DC = "NX729J SuperSpeed hub BOS and short USB2 companion keyboard or mouse test";
SYSCTL_PROC(_kern, OID_AUTO, nxss_hid, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2,
            nx_ss_hid_action, "I", d_nx_ss_hid);
static const char d_nx_ss_check[] BDE_DC = "NX729J check an inherited USB-only PIPE on a powered dock";
static const char d_nx_ss[] BDE_DC = "NX729J one SuperSpeed hub descriptor probe after the PIPE check";
SYSCTL_PROC(_kern, OID_AUTO, nxss_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_ss_check_action, "I", d_nx_ss_check);
SYSCTL_PROC(_kern, OID_AUTO, nxss_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_ss_action, "I", d_nx_ss);
static int nx_ss_cold_check_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,3,req);
}
static int nx_ss_cold_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,4,req);
}
static int nx_ss_cold_hid_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg2)
  return nx_ss_request(oidp,arg1,5,req);
}
static const char d_nx_ss_cold_check[] BDE_DC = "NX729J check cold USB PHY and independent UTMI, no controller writes";
static const char d_nx_ss_cold[] BDE_DC = "NX729J start cold USB-only PHY for one powered hub probe";
static const char d_nx_ss_cold_hid[] BDE_DC = "NX729J start cold USB-only PHY with companion keyboard or mouse";
SYSCTL_PROC(_kern, OID_AUTO, nxss_cold_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 3,
            nx_ss_cold_check_action, "I", d_nx_ss_cold_check);
SYSCTL_PROC(_kern, OID_AUTO, nxss_cold, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 4,
            nx_ss_cold_action, "I", d_nx_ss_cold);
SYSCTL_PROC(_kern, OID_AUTO, nxss_cold_hid, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 5,
            nx_ss_cold_hid_action, "I", d_nx_ss_cold_hid);
static const char d_nx_host_rails[] BDE_DC = "Last completed USB supply checks incl. VSET and VSET_VALID in mV";
SYSCTL_PROC(_kern, OID_AUTO, nxhost_rails, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 24,
            nx_connector_snapshot, "A", d_nx_host_rails);
static const char d_nx_host_audit_start[] BDE_DC = "NX729J read-only USB2 host audit by fresh UCSI generation";
static const char d_nx_host_audit[] BDE_DC = "NX729J cached USB2 host audit, no controller start";
SYSCTL_PROC(_kern, OID_AUTO, nxhost_audit_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_host_audit_action, "I", d_nx_host_audit_start);
static const char d_nx_screen_audit[] BDE_DC = "NX729J powered display USB2 observation only, no host grant";
SYSCTL_PROC(_kern, OID_AUTO, nxscreen_audit_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_screen_audit_action, "I", d_nx_screen_audit);
SYSCTL_PROC(_kern, OID_AUTO, nxhost_audit, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 11,
            nx_connector_snapshot, "A", d_nx_host_audit);
static const char d_nx_ucsi[] BDE_DC = "NX729J cached connector query (no role change)";
SYSCTL_PROC(_kern, OID_AUTO, nxucsi_query, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_connector_query, "I", d_nx_query);
SYSCTL_PROC(_kern, OID_AUTO, nxucsi, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_connector_snapshot, "A", d_nx_ucsi);
static const char d_nx_ucsi_events[] BDE_DC = "NX729J cached UCSI connector indication and ACK history";
SYSCTL_PROC(_kern, OID_AUTO, nxucsi_events, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 7,
            nx_connector_snapshot, "A", d_nx_ucsi_events);
static const char d_nx_pd_contract[] BDE_DC = "NX729J cached UCSI RDO, BC status and PPM capability fields";
SYSCTL_PROC(_kern, OID_AUTO, nxpd_contract, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 10,
            nx_connector_snapshot, "A", d_nx_pd_contract);
static const char d_nx_input_query[] BDE_DC = "NX729J manual USB input voltage and current GETs";
static const char d_nx_input[] BDE_DC = "NX729J cached USB input in microvolts and signed microamps";
SYSCTL_PROC(_kern, OID_AUTO, nxusbinput_query, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1,
            nx_connector_query, "I", d_nx_input_query);
SYSCTL_PROC(_kern, OID_AUTO, nxusbinput, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 1,
            nx_connector_snapshot, "A", d_nx_input);
static const char d_nx_power_query[] BDE_DC = "One NX729J PMIC GET (1 USB TEMP, 2 cycles, 3 PMIC, 4/5 SMB, 6 series delta, 7 USB present, 8 USB type)";
static const char d_nx_power[] BDE_DC = "Last optional NX729J A17 power sensor reply, signed raw word";
SYSCTL_PROC(_kern, OID_AUTO, nxpower_query, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 5,
            nx_connector_query, "I", d_nx_power_query);
SYSCTL_PROC(_kern, OID_AUTO, nxpower, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 5,
            nx_connector_snapshot, "A", d_nx_power);
static const char d_nx_pan_enable[] BDE_DC = "Subscribe to PMIC port 0 Alt Mode notifications until reboot (no role change)";
static const char d_nx_pan[] BDE_DC = "NX729J cached Alt Mode subscription and ACK status";
SYSCTL_PROC(_kern, OID_AUTO, nxpan_enable, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2,
            nx_connector_query, "I", d_nx_pan_enable);
SYSCTL_PROC(_kern, OID_AUTO, nxpan, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 2,
            nx_connector_snapshot, "A", d_nx_pan);
static const char d_nx_pan_refresh[] BDE_DC = "Once, re-enable PAN for the measured display generation";
static const char d_nx_pan_refresh_info[] BDE_DC = "NX729J PAN re-enable status, not HPD or lane ownership";
SYSCTL_PROC(_kern, OID_AUTO, nxpan_refresh, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 15,
            nx_connector_query, "I", d_nx_pan_refresh);
SYSCTL_PROC(_kern, OID_AUTO, nxpan_refresh_info, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 15,
            nx_connector_snapshot, "A", d_nx_pan_refresh_info);
static const char d_nx_pan_rx[] BDE_DC = "NX729J cached PAN receive history before port filtering";
SYSCTL_PROC(_kern, OID_AUTO, nxpan_rx, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 6,
            nx_connector_snapshot, "A", d_nx_pan_rx);
static const char d_nx_pan_cause[] BDE_DC = "NX729J cached first withdrawal of the latest port-0 PAN";
SYSCTL_PROC(_kern, OID_AUTO, nxpan_cause, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 9,
            nx_connector_snapshot, "A", d_nx_pan_cause);
static const char d_nx_domains_query[] BDE_DC = "NX729J read ADSP domain state once, 1 sensor, 2 audio";
static const char d_nx_domains[] BDE_DC = "NX729J cached ADSP sensor and audio PDR replies";
SYSCTL_PROC(_kern, OID_AUTO, nxdomains_query, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 14,
            nx_connector_query, "I", d_nx_domains_query);
SYSCTL_PROC(_kern, OID_AUTO, nxdomains, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 14,
            nx_connector_snapshot, "A", d_nx_domains);
static const char d_nx_sensors_query[] BDE_DC = "NX729J manual SSC metadata discovery on a live ADSP (no streaming)";
static const char d_nx_sensors[] BDE_DC = "NX729J cached SSC metadata (light, proximity, accel, gyro, mag, pressure)";
SYSCTL_PROC(_kern, OID_AUTO, nxsensors_query, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 3,
            nx_connector_query, "I", d_nx_sensors_query);
SYSCTL_PROC(_kern, OID_AUTO, nxsensors, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 3,
            nx_connector_snapshot, "A", d_nx_sensors);
static const char d_nx_trial_query[] BDE_DC = "NX729J manual SSC trial, kind 1..6 or round*512 + tried*8 + kind";
static const char d_nx_trial[] BDE_DC = "NX729J cached individual SSC observation following a confirmed disable";
SYSCTL_PROC(_kern, OID_AUTO, nxsample_query, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 4,
            nx_connector_query, "I", d_nx_trial_query);
SYSCTL_PROC(_kern, OID_AUTO, nxsample, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 4,
            nx_connector_snapshot, "A", d_nx_trial);

static const char d_nx_alt[] BDE_DC = "NX729J cached PMIC USB-C Alt Mode indications (no link training)";
SYSCTL_PROC(_kern, OID_AUTO, nxalt, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_altmode_snapshot, "A", d_nx_alt);
static const char d_nx_probe[] BDE_DC = "Sample NX729J once (1 DSI0, 2 Type-C, 3 TSENS, 4 fan pins/PWM, 5 ADSP IRQ/RSC, 6 game switch, 7 PDC6, 8 SCPQ, 9 audio pins, 10 Bluetooth firmware, 11 shoulder/motor/RGB pins, 12 DP switch pins, 13 I2C pads/GCC, 14 PMK ADC status, 15 SoC platform, 16 PM8550B BCL, 17 USB supply, 18 PMIC thermal alarms)";
static const char d_nx_alarm[] BDE_DC = "Cached NX729J PM8550 and PM8550B thermal alarm stages and thresholds";
SYSCTL_PROC(_kern, OID_AUTO, nxalarms, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_ALARM_READ,
            nx_hw_snapshot, "A", d_nx_alarm);
static const char d_nx_supply[] BDE_DC = "Last manual NX729J USB input limits, APSD and boost status. No port control";
SYSCTL_PROC(_kern, OID_AUTO, nxusbsupply, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_SUPPLY_READ,
            nx_hw_snapshot, "A", d_nx_supply);
static const char d_nx_bcl[] BDE_DC = "Last manual NX729J PM8550B current limiter observation. No PMIC setup";
SYSCTL_PROC(_kern, OID_AUTO, nxbcl, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_BCL_READ,
            nx_hw_snapshot, "A", d_nx_bcl);
static const char d_nx_soc[] BDE_DC = "Last manual NX729J SMEM platform observation. No serial, no sensor activation";
SYSCTL_PROC(_kern, OID_AUTO, nxsoc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_SOC_READ,
            nx_hw_snapshot, "A", d_nx_soc);
static const char d_nx_adc[] BDE_DC = "Last manual NX729J PMK8550 ADC SDAM status. No conversion or temperature data";
SYSCTL_PROC(_kern, OID_AUTO, nxadc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_ADC_READ,
            nx_hw_snapshot, "A", d_nx_adc);
static const char d_nx_buses[] BDE_DC = "Last manual NX729J I2C pad and clock sample. No engine access";
SYSCTL_PROC(_kern, OID_AUTO, nxbuses, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_BUSES_READ,
            nx_hw_snapshot, "A", d_nx_buses);
static const char d_nx_dpsw[] BDE_DC = "Last manual NX729J TLMM 11, 90 and 91 sample. No role, switch or PHY changes";
SYSCTL_PROC(_kern, OID_AUTO, nxdpsw, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_DP_SWITCH_READ,
            nx_hw_snapshot, "A", d_nx_dpsw);
static const char d_nx_accessory[] BDE_DC = "Last manual NX729J shoulder, motor and RGB pin configurations. No I2C or output changes";
SYSCTL_PROC(_kern, OID_AUTO, nxaccessory, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_ACCESSORY_READ,
            nx_hw_snapshot, "A", d_nx_accessory);
static const char d_nx_bt[] BDE_DC = "NX729J cached Bluetooth transport and firmware check, no power or UART access";
SYSCTL_PROC(_kern, OID_AUTO, nxbt, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_BT_READ,
            nx_hw_snapshot, "A", d_nx_bt);
static const char d_nx_audio[] BDE_DC = "Last manual NX729J WCD/TFA reset and IRQ pin snapshot. No amplifier, bus or DSP startup";
SYSCTL_PROC(_kern, OID_AUTO, nxaudio, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_AUDIO_READ,
            nx_hw_snapshot, "A", d_nx_audio);
static const char d_nx_charge[] BDE_DC = "Last explicit PM8550B charger phase and input path, no gauge or current measurement";
SYSCTL_PROC(_kern, OID_AUTO, nxcharge, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_CHARGE_READ,
            nx_hw_snapshot, "A", d_nx_charge);
static const char d_nx_pdc[] BDE_DC = "Last manual NX729J PDC6 observation, no IRQ attach";
SYSCTL_PROC(_kern, OID_AUTO, nxpdc6, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_PDC_READ,
            nx_hw_snapshot, "A", d_nx_pdc);
static const char d_nx_game[] BDE_DC = "Last manual NX729J game switch sample, no key events";
SYSCTL_PROC(_kern, OID_AUTO, nxgame, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_GAME_READ,
            nx_hw_snapshot, "A", d_nx_game);
static const char d_nx_adsp[] BDE_DC = "NX729J last explicit ADSP interrupt and RSC snapshot, no startup";
SYSCTL_PROC(_kern, OID_AUTO, nxadsp, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_ADSP_READ,
            nx_hw_snapshot, "A", d_nx_adsp);
static const char d_nx_fan[] BDE_DC = "Last explicit NX729J fan tachometer pin observation";
SYSCTL_PROC(_kern, OID_AUTO, nxfan, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_FAN_READ,
            nx_hw_snapshot, "A", d_nx_fan);
static const char d_nx_temp[] BDE_DC = "Last explicit NX729J TSENS sample, 16/16/9 zones in tenths of a degree Celsius";
SYSCTL_PROC(_kern, OID_AUTO, nxtemp, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_TSENS_READ,
            nx_hw_snapshot, "A", d_nx_temp);
static const char d_nx_bright[] BDE_DC = "NX729J panel step (-1 down, 1 up, 0 capture or restore boot level)";
static const char d_nx_delta[] BDE_DC = "NX729J one signed DCS brightness delta, magnitude 1..32 after verified capture";
SYSCTL_PROC(_kern, OID_AUTO, nxbright_delta, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, NX_DBV_DELTA,
            nx_hw_action, "I", d_nx_delta);
static const char d_nx_panel[] BDE_DC = "Last explicit NX729J panel sample";
static const char d_nx_port[] BDE_DC = "Last explicit NX729J Type-C sample";
SYSCTL_PROC(_kern, OID_AUTO, nxprobe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_hw_action, "I", d_nx_probe);
SYSCTL_PROC(_kern, OID_AUTO, nxbright, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, NX_DBV_STEP,
            nx_hw_action, "I", d_nx_bright);
SYSCTL_PROC(_kern, OID_AUTO, nxpanel, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_PANEL_READ,
            nx_hw_snapshot, "A", d_nx_panel);
SYSCTL_PROC(_kern, OID_AUTO, nxtypec, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_PORT_READ,
            nx_hw_snapshot, "A", d_nx_port);
