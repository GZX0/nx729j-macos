// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by the macOS branch of BootDiagExport.c. The GT9916R driver
// handles the mode change on its own work loop at the next gesture.
#pragma once

extern int nx_scroll_mode(int) __attribute__((weak_import));
extern int nx_scroll_counters(uint32_t *, unsigned) __attribute__((weak_import));

static int nx_scroll_control SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
  const int auth = unixnu_require_root(req);
  if (auth) return auth;
  if (req->newptr && req->newlen != sizeof(int)) return EINVAL;
  if (!nx_scroll_mode) return ENOTSUP;
  int value = nx_scroll_mode(-1);
  if (value < 0) return ENOTSUP;
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (value != 0 && value != 1) return EINVAL;
  return nx_scroll_mode(value) == value ? 0 : ENOTSUP;
}

static int nx_scroll_snapshot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  if (req->newptr) return EPERM;
  uint32_t v[7];
  if (!nx_scroll_counters || nx_scroll_counters(v, 7) != 7) return ENOTSUP;
  static const char fmt[] BDE_DC =
    "mode=%u pair_frames=%u starts=%u moves=%u finishes=%u aborts=%u hid_errors=%u";
  char text[192];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
  const int n = snprintf(text, sizeof text, fmt, v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
#pragma clang diagnostic pop
  if (n < 0 || (size_t)n >= sizeof text) return EOVERFLOW;
  return SYSCTL_OUT(req, text, (size_t)n + 1);
}
static const char d_nxscroll[] BDE_DC = "NX729J next gesture: 0 direct, 1 vertical two-finger drag";
static const char d_nxscroll_diag[] BDE_DC = "NX729J gesture counters since boot, no coordinates";
SYSCTL_PROC(_kern, OID_AUTO, nxscroll, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            nx_scroll_control, "I", d_nxscroll);
SYSCTL_PROC(_kern, OID_AUTO, nxscroll_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            nx_scroll_snapshot, "A", d_nxscroll_diag);
