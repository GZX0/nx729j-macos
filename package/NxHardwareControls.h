// SPDX-License-Identifier: MIT
// Included by BootDiagExport.c. No probing on boot, sysctl -a, a size query,
// a failed copyin/out, or an unprivileged request. Reads are cached only.
#pragma once

enum { NX_PANEL_READ = 1, NX_PORT_READ = 2, NX_TSENS_READ = 3, NX_DBV_STEP = 4, NX_REPORT_SIZE = 512 };
static char nx_hw_report[NX_TSENS_READ][NX_REPORT_SIZE];
static unsigned nx_hw_busy;

static int nx_hw_action SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  int value = 0;
  if (req->newptr && req->newlen != sizeof value) return EINVAL;
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (arg2 == NX_DBV_STEP) {
    if (value < -1 || value > 1) return EINVAL;
    if (!nx_panel_step || !nx_panel_status) return ENOTSUP;
  } else if (value != NX_PANEL_READ && value != NX_PORT_READ && value != NX_TSENS_READ) return EINVAL;
  const int which = arg2 == NX_DBV_STEP ? NX_PANEL_READ : value;
  int (*sample)(char *, unsigned) = which == NX_PANEL_READ ? nx_panel_status :
      (which == NX_PORT_READ ? nx_port_status : nx_tsens_status);
  if (!sample) return ENOTSUP;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  char *text = nx_hw_report[which - 1];
  text[0] = 0;
  const int rc = arg2 == NX_DBV_STEP ? nx_panel_step(value) : 0;
  const int n = sample(text, NX_REPORT_SIZE);
  const int ok = n > 0 && n < NX_REPORT_SIZE;
  text[ok ? n : 0] = 0;
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  if (rc) return rc;
  if (which == NX_TSENS_READ &&
      (n == -EBUSY || n == -ENOTSUP || n == -EINVAL || n == -EOVERFLOW)) return -n;
  return ok ? 0 : EIO;
}

static int nx_hw_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1)
  if (req->newptr) return EPERM;
  if (arg2 != NX_PANEL_READ && arg2 != NX_PORT_READ && arg2 != NX_TSENS_READ) return EINVAL;
  if (__atomic_exchange_n(&nx_hw_busy, 1u, __ATOMIC_ACQUIRE)) return EBUSY;
  char text[NX_REPORT_SIZE];
  const size_t n = strlcpy(text, nx_hw_report[arg2 - 1], sizeof text);
  __atomic_store_n(&nx_hw_busy, 0u, __ATOMIC_RELEASE);
  if (!n || n >= sizeof text) return ENOENT;
  return SYSCTL_OUT(req, text, n + 1);
}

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

static const char d_nx_alt[] BDE_DC = "NX729J cached PMIC USB-C Alt Mode indications (no link training)";
SYSCTL_PROC(_kern, OID_AUTO, nxalt, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_altmode_snapshot, "A", d_nx_alt);
static const char d_nx_probe[] BDE_DC = "Sample NX729J once (1 DSI0, 2 Type-C, 3 TSENS)";
static const char d_nx_temp[] BDE_DC = "Last explicit NX729J CPU, GPU and DDR sample (tenths of a degree Celsius)";
SYSCTL_PROC(_kern, OID_AUTO, nxtemp, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, NX_TSENS_READ,
            nx_hw_snapshot, "A", d_nx_temp);
static const char d_nx_bright[] BDE_DC = "NX729J panel step (-1 down, 1 up, 0 capture or restore boot level)";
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
