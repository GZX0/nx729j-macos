// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int mode, writes, available = 1;
static int (*nx_scroll_mode)(int);
static int (*nx_scroll_counters)(uint32_t *, unsigned);
static int change(int v) {
    if (!available) return -1;
    if (v == -1) return mode;
    assert(v == 0 || v == 1);
    ++writes;
    return mode = v;
}
static int snapshot(uint32_t *p, unsigned n) {
    assert(n == 7);
    p[0] = mode;
    for (unsigned i=1; i<n; i++) p[i] = UINT32_MAX;
    return available ? 7 : -1;
}
struct request { const int *newptr; size_t newlen; int uid, error; };
static int unixnu_require_root(struct request *r) { return r->newptr && r->uid ? EPERM : 0; }
static int sysctl_handle_int(void *oidp, int *v, int unused, struct request *r) {
    assert(*v == mode);
    if (r->error) return r->error;
    if (r->newptr) *v = *r->newptr;
    return 0;
}
static int capture(struct request *r, const char *s, size_t length) {
    assert(!r->newptr && length == strlen(s)+1);
    assert(!strcmp(s,"mode=1 pair_frames=4294967295 starts=4294967295 moves=4294967295 "
                     "finishes=4294967295 aborts=4294967295 hid_errors=4294967295"));
    return r->error;
}
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct request *req)
#define SYSCTL_OUT capture
#define BDE_DC
enum { CTLTYPE_STRING = 1, CTLTYPE_INT = 2, CTLFLAG_RD = 4, CTLFLAG_RW = 12, CTLFLAG_LOCKED = 16 };
struct registration { int flags; const char *desc; int (*fn) SYSCTL_HANDLER_ARGS; };
#define SYSCTL_PROC(parent, oid, key, flags, ptr, arg, fn, fmt, desc) \
    static const struct registration key = {flags,desc,fn}
#include "ScrollControls.inc"
#define RUN(reg) reg.fn(NULL,NULL,0,&req)
int main(void) {
    struct request req = {NULL,0,501,0};
    assert(nxscroll.flags == (CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED));
    assert(nxscroll_diag.flags == (CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED));
    assert(*nxscroll.desc && *nxscroll_diag.desc);
    assert(RUN(nxscroll)==ENOTSUP && RUN(nxscroll_diag)==ENOTSUP);
    nx_scroll_mode=change;
    nx_scroll_counters=snapshot;
    assert(!RUN(nxscroll) && !writes);
    int v=1;
    req.newptr=&v; req.newlen=sizeof v;
    assert(RUN(nxscroll)==EPERM && RUN(nxscroll_diag)==EPERM);
    req.uid=0;
    assert(RUN(nxscroll_diag)==EPERM);
    req.newlen=1;
    assert(RUN(nxscroll)==EINVAL);
    req.newlen=sizeof v;
    req.error=EFAULT;
    assert(RUN(nxscroll)==EFAULT);
    req.error=0;
    v=-1; assert(RUN(nxscroll)==EINVAL);
    v=2; assert(RUN(nxscroll)==EINVAL && !writes);
    v=1; assert(!RUN(nxscroll) && writes==1 && mode==1);
    req.newptr=NULL; req.newlen=0; req.uid=501;
    assert(!RUN(nxscroll_diag) && !RUN(nxscroll) && writes==1);
    req.error=ENOMEM;
    assert(RUN(nxscroll_diag)==ENOMEM);
    req.error=0; available=0;
    assert(RUN(nxscroll)==ENOTSUP && RUN(nxscroll_diag)==ENOTSUP);
    req.newptr=&v; req.newlen=sizeof v; req.uid=0;
    v=0;
    assert(RUN(nxscroll)==ENOTSUP && writes==1);
    available=1;
    assert(!RUN(nxscroll) && writes==2 && mode==0);
}
