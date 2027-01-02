// SPDX-License-Identifier: MIT
// Exercise BootDiagExport.c without a PMIC, Wi-Fi, or an XNU SDK.
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>

struct sysctl_req {
    const void *newptr;
    size_t newlen;
    int copy_error, old_value, copyin_error;
};
static unsigned uid;
static unsigned kauth_cred_get(void) { return uid; }
static unsigned kauth_cred_getuid(unsigned cred) { return cred; }

static struct {
    int state, result, queries, starts, copies;
} command;
static int request(int start) {
    if (!start) {
        ++command.queries;
        return command.state;
    }
    assert(start == 1 && !uid);
    ++command.starts;
    return command.result;
}
static int sysctl_handle_int(void *oidp, int *value, int arg, struct sysctl_req *req) {
    ++command.copies;
    req->old_value = *value;
    if (req->copy_error) return req->copy_error;
    if (req->newptr) {
        assert(!uid && req->newlen == sizeof *value);
        if (req->copyin_error) return req->copyin_error;
        memcpy(value, req->newptr, sizeof *value);
    }
    return 0;
}

enum { CAP = 16384 };
static struct previous {
    int fail_alloc, length, allocs, frees, reads, outputs;
    unsigned char buffer[CAP + 2];
} prev;
static void *IOMallocData(size_t size) {
    assert(size == CAP && !prev.allocs);
    ++prev.allocs;
    memset(prev.buffer, 0xa5, sizeof prev.buffer);
    return prev.fail_alloc ? NULL : prev.buffer + 1;
}
static void IOFreeData(void *ptr, size_t size) {
    assert(ptr == prev.buffer + 1 && size == CAP && prev.allocs && !prev.frees);
    assert(prev.buffer[0] == 0xa5 && prev.buffer[CAP + 1] == 0xa5);
    ++prev.frees;
}
static int previous_text(char *out, size_t size) {
    assert((void *)out == prev.buffer + 1 && size == CAP && !prev.frees);
    ++prev.reads;
    // Leave the buffer unterminated so the handler must append the NUL.
    if (prev.length > 0 && prev.length < CAP) memset(out, '7', (size_t)prev.length);
    return prev.length;
}
static int capture(struct sysctl_req *req, const char *out, size_t size) {
    assert(!req->newptr && !prev.frees && prev.length > 0 && prev.length < CAP);
    assert(size == (size_t)prev.length + 1 && out[size - 1] == '\0');
    for (size_t i = 0; i < size - 1; ++i) assert(out[i] == '7');
    ++prev.outputs;
    return req->copy_error;
}

static int (*nx_battery_request)(int);
static int (*nx_ipcc_claim)(int);
static int (*nx_pdc_parent)(int);
static int (*nx_pdc_pin)(int);
static int (*nx_pdc_spi)(int);
static int (*nx_pdc_enable)(int);
static int (*nx_adsp_start)(int);
static int (*nx_glink_start)(int);
static int (*nx_ucsi_start)(int);
static int (*nx_battery_publish)(int);
static int (*nx_battery_prev_text)(char *, size_t);
static int (*nx_desk_prev_text)(char *, size_t);
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_OUT capture
#define BDE_DC
enum { CTLTYPE_INT = 1, CTLTYPE_STRING = 2, CTLFLAG_RD = 4, CTLFLAG_WR = 8,
       CTLFLAG_RW = 12, CTLFLAG_LOCKED = 16 };
struct registration {
    const char *parent, *format, *description;
    int flags;
    int (*handler) SYSCTL_HANDLER_ARGS;
};
#define SYSCTL_PROC(parent, oid, key, flags, ptr, arg, fn, fmt, desc) \
    static const struct registration key = {#parent, fmt, desc, flags, fn}
#include "BatterySysctl.inc"

static int run(const struct registration *reg, struct sysctl_req *req) {
    assert(!strcmp(reg->parent, "_kern") && *reg->description);
    return reg->handler(NULL, NULL, 0, req);
}

static void test_start(void) {
    assert(nxbat_start.flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxbat_start.format, "I"));
    struct sysctl_req read = {0};
    assert(run(&nxbat_start, &read) == ENOTSUP);
    nx_battery_request = request;
    uid = 501;
    for (int state = 0; state <= 4; ++state) {
        command.state = state;
        assert(run(&nxbat_start, &read) == 0 && read.old_value == state);
    }
    assert(command.queries == 5 && command.copies == 5 && !command.starts);

    int value = 1;
    struct sysctl_req write = {.newptr = &value, .newlen = sizeof value};
    assert(run(&nxbat_start, &write) == EPERM);
    assert(command.queries == 5 && command.copies == 5);
    uid = 0;
    command.state = 1;
    const size_t invalid_sizes[] = {0, 1, sizeof value - 1, sizeof value + 1, (size_t)-1};
    for (size_t i = 0; i < sizeof invalid_sizes / sizeof *invalid_sizes; ++i) {
        write.newlen = invalid_sizes[i];
        assert(run(&nxbat_start, &write) == EINVAL);
    }
    assert(command.copies == 5);
    write.newlen = sizeof value;
    write.copy_error = EFAULT;
    assert(run(&nxbat_start, &write) == EFAULT);
    write.copy_error = 0;
    const int invalid[] = {INT_MIN, -1, 0, 2, 3, 4, INT_MAX};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        value = invalid[i];
        assert(run(&nxbat_start, &write) == EINVAL);
    }
    assert(!command.starts);
    value = 1;
    const int results[] = {-EAGAIN, -EALREADY, -ENOTSUP, -EINVAL, EBUSY, 0};
    for (size_t i = 0; i < sizeof results / sizeof *results; ++i) {
        command.result = results[i];
        assert(run(&nxbat_start, &write) == (results[i] < 0 ? -results[i] : results[i]));
        assert(write.old_value == 1 && command.starts == (int)i + 1);
    }
}

static struct {
    int state, queries, requests, result;
} ipcc;
static int claim(int action) {
    if (!action) { ++ipcc.queries; return ipcc.state; }
    assert(!uid && action == 1);
    ++ipcc.requests;
    if (ipcc.state) return ipcc.state == 2 ? -EALREADY : -EBUSY;
    if (!ipcc.result) ipcc.state = 2;
    else if (ipcc.result == -EIO) ipcc.state = 3;
    return ipcc.result;
}

static void test_ipcc(void) {
    const int starts = command.starts, queries = command.queries, copies = command.copies;
    assert(nxipcc_claim.flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxipcc_claim.format, "I"));
    int value = 1;
    struct sysctl_req read = {0}, write = {.newptr = &value, .newlen = sizeof value};
    uid = 0;
    assert(run(&nxipcc_claim, &read) == ENOTSUP && run(&nxipcc_claim, &write) == ENOTSUP);
    nx_ipcc_claim = claim;
    uid = 501;
    assert(run(&nxipcc_claim, &write) == EPERM);
    uid = 0;
    const size_t sizes[] = {0, 1, sizeof value - 1, sizeof value + 1, (size_t)-1};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        write.newlen = sizes[i];
        assert(run(&nxipcc_claim, &write) == EINVAL);
    }
    assert(!ipcc.queries && !ipcc.requests && copies == command.copies);
    write.newlen = sizeof value;
    uid = 501;
    for (int state = 0; state <= 3; ++state) {
        ipcc.state = state;
        assert(run(&nxipcc_claim, &read) == 0 && read.old_value == state);
        assert(ipcc.queries == state + 1 && !ipcc.requests);
    }
    uid = 0;
    // A corrupt cached state must never reach copyout or the action.
    ipcc.state = 4;
    assert(run(&nxipcc_claim, &read) == EIO);
    ipcc.state = -EIO;
    assert(run(&nxipcc_claim, &write) == EIO && command.copies == copies + 4);
    // The cached "claiming" state equals the command value. An incomplete
    // user copy must never be interpreted as permission to request it.
    ipcc.state = 1;
    read.copy_error = EFAULT;
    assert(run(&nxipcc_claim, &read) == EFAULT);
    read.copy_error = 0;
    write.copy_error = ENOMEM;
    assert(run(&nxipcc_claim, &write) == ENOMEM);
    write.copy_error = 0;
    write.copyin_error = EFAULT;
    assert(run(&nxipcc_claim, &write) == EFAULT);
    write.copyin_error = 0;
    const int invalid[] = {INT_MIN, -1, 0, 2, 3, INT_MAX};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        value = invalid[i];
        assert(run(&nxipcc_claim, &write) == EINVAL);
    }
    assert(!ipcc.requests);
    value = 1;
    assert(run(&nxipcc_claim, &write) == EBUSY && write.old_value == 1);
    ipcc.state = 0;
    const int results[] = {-EBUSY, ENOTSUP, -EAGAIN, 0};
    for (size_t i = 0; i < sizeof results / sizeof *results; ++i) {
        ipcc.result = results[i];
        assert(run(&nxipcc_claim, &write) == (results[i] < 0 ? -results[i] : results[i]));
        assert(!write.old_value && ipcc.requests == (int)i + 2);
    }
    assert(run(&nxipcc_claim, &read) == 0 && read.old_value == 2);
    assert(run(&nxipcc_claim, &write) == EALREADY && write.old_value == 2);
    ipcc.state = 0;
    ipcc.result = -EIO;
    assert(run(&nxipcc_claim, &write) == EIO);
    assert(run(&nxipcc_claim, &read) == 0 && read.old_value == 3);
    assert(run(&nxipcc_claim, &write) == EBUSY && write.old_value == 3);
    assert(ipcc.requests == 8 && command.starts == starts && command.queries == queries);
}

static void test_parent(void) {
    const int previous = ipcc.requests, starts = command.starts;
    struct sysctl_req read = {0};
    int value = 1;
    struct sysctl_req write = {.newptr = &value, .newlen = sizeof value};
    assert(nxpdc_parent.flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxpdc_parent.format, "I") && run(&nxpdc_parent,&read)==ENOTSUP);
    nx_pdc_parent = claim;
    nx_ipcc_claim = NULL;
    uid=501;
    for (ipcc.state=0;ipcc.state<=4;++ipcc.state) {
        assert(!run(&nxpdc_parent,&read) && read.old_value==ipcc.state);
        assert(run(&nxpdc_parent,&write)==EPERM);
    }
    uid=0;
    assert(run(&nxpdc_parent,&read)==EIO);
    ipcc.state=0;
    ipcc.result=-ENOTSUP;
    value=2;
    assert(run(&nxpdc_parent,&write)==EINVAL && ipcc.requests==previous);
    value=1;
    assert(run(&nxpdc_parent,&write)==ENOTSUP && ipcc.requests==previous+1 && command.starts==starts);
    assert(nxpdc_pin.flags==(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxpdc_pin.format,"I") && run(&nxpdc_pin,&read)==ENOTSUP);
    nx_pdc_parent=NULL;
    nx_pdc_pin=claim;
    uid=501;
    for (ipcc.state=0;ipcc.state<=3;++ipcc.state) {
        assert(!run(&nxpdc_pin,&read) && read.old_value==ipcc.state);
        assert(run(&nxpdc_pin,&write)==EPERM);
    }
    uid=0;
    assert(run(&nxpdc_pin,&read)==EIO);
    ipcc.state=0;
    value=2;
    assert(run(&nxpdc_pin,&write)==EINVAL);
    value=1;
    write.copyin_error=EFAULT;
    assert(run(&nxpdc_pin,&write)==EFAULT && ipcc.requests==previous+1);
    write.copyin_error=0;
    ipcc.result=0;
    assert(!run(&nxpdc_pin,&write) && ipcc.requests==previous+2 && command.starts==starts);
}

static void test_spi(void) {
    const int previous = ipcc.requests, starts = command.starts, queries = command.queries;
    int value = 1;
    struct sysctl_req read = {0}, write = {.newptr = &value, .newlen = sizeof value};
    assert(nxpdc_spi.flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxpdc_spi.format, "I"));
    assert(run(&nxpdc_spi, &read) == ENOTSUP && run(&nxpdc_spi, &write) == ENOTSUP);
    nx_pdc_pin = NULL;
    nx_pdc_spi = claim;
    uid = 501;
    for (ipcc.state = 0; ipcc.state <= 4; ++ipcc.state) {
        assert(!run(&nxpdc_spi, &read) && read.old_value == ipcc.state);
        assert(run(&nxpdc_spi, &write) == EPERM);
    }
    uid = 0;
    assert(run(&nxpdc_spi, &read) == EIO && run(&nxpdc_spi, &write) == EIO);
    ipcc.state = -1;
    assert(run(&nxpdc_spi, &read) == EIO && run(&nxpdc_spi, &write) == EIO);
    ipcc.state = 0;
    write.newlen = sizeof value - 1;
    assert(run(&nxpdc_spi, &write) == EINVAL);
    write.newlen = sizeof value;
    value = 0;
    assert(run(&nxpdc_spi, &write) == EINVAL);
    value = 2;
    assert(run(&nxpdc_spi, &write) == EINVAL);
    value = 1;
    write.copy_error = EFAULT;
    assert(run(&nxpdc_spi, &write) == EFAULT);
    write.copy_error = 0;
    write.copyin_error = EFAULT;
    assert(run(&nxpdc_spi, &write) == EFAULT && ipcc.requests == previous);
    write.copyin_error = 0;
    ipcc.result = -EBUSY;
    assert(run(&nxpdc_spi, &write) == EBUSY && ipcc.requests == previous + 1);
    ipcc.result = 0;
    assert(!run(&nxpdc_spi, &write) && write.old_value == 0);
    assert(!run(&nxpdc_spi, &read) && read.old_value == 2 && ipcc.requests == previous + 2);
    assert(command.starts == starts && command.queries == queries);
}

static unsigned source_reads, source_writes;
static int publish(int action) {
    if (action == -1) { ++source_reads; return 1; }
    assert(!uid && (action == 0 || action == 1));
    ++source_writes;
    return action == 0 ? 0 : -EAGAIN;
}

static void test_publish(void) {
    assert(nxbat_publish.flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxbat_publish.format, "I"));
    struct sysctl_req read = {0};
    assert(run(&nxbat_publish, &read) == ENOTSUP);
    nx_battery_publish = publish;
    uid = 501;
    assert(run(&nxbat_publish, &read) == 0 && read.old_value == 1);
    int value = 1;
    struct sysctl_req write = {.newptr = &value, .newlen = sizeof value};
    assert(run(&nxbat_publish, &write) == EPERM);
    assert(source_reads == 1 && !source_writes);
    uid = 0;
    write.newlen++;
    assert(run(&nxbat_publish, &write) == EINVAL);
    write.newlen = sizeof value;
    write.copy_error = EFAULT;
    assert(run(&nxbat_publish, &write) == EFAULT);
    write.copy_error = 0;
    const int invalid[] = {INT_MIN, -1, 2, INT_MAX};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        value = invalid[i];
        assert(run(&nxbat_publish, &write) == EINVAL);
    }
    assert(!source_writes);
    value = 1;
    assert(run(&nxbat_publish, &write) == EAGAIN && source_writes == 1);
    value = 0;
    assert(run(&nxbat_publish, &write) == 0 && source_writes == 2);
}

static void check_previous(int length, int copy_error, int expected) {
    struct sysctl_req read = {.copy_error = copy_error};
    prev = (struct previous){.length = length};
    assert(run(&nxprevbat, &read) == expected);
    assert(prev.allocs == 1 && prev.reads == 1 && prev.frees == 1);
    assert(prev.outputs == (length > 0 && length < CAP));
}

static void test_previous(void) {
    assert(nxprevbat.flags == (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED));
    assert(!strcmp(nxprevbat.format, "A"));
    nx_battery_request = NULL;
    struct sysctl_req read = {0};
    assert(run(&nxprevbat, &read) == ENOTSUP);
    assert(nxprevdesk.flags == (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED));
    assert(!strcmp(nxprevdesk.format, "A"));
    assert(run(&nxprevdesk, &read) == ENOTSUP);
    nx_desk_prev_text = previous_text;
    assert(run(&nxprevdesk, &(struct sysctl_req){.newptr = "1", .newlen = 2}) == EPERM);
    prev = (struct previous){.length = 30};
    assert(!run(&nxprevdesk, &read) && prev.outputs == 1 && prev.frees == 1);
    prev = (struct previous){0};
    assert(run(&nxprevdesk, &read) == ENOENT && prev.reads == 1 && prev.frees == 1);
    prev = (struct previous){0};
    assert(run(&nxprevbat, &read) == ENOTSUP);
    nx_battery_prev_text = previous_text;
    struct sysctl_req write = {.newptr = "1", .newlen = 2};
    uid = 0;
    assert(run(&nxprevbat, &write) == EPERM);
    uid = 501;
    assert(run(&nxprevbat, &write) == EPERM);
    assert(!prev.allocs && !prev.reads && !prev.outputs);
    prev.fail_alloc = 1;
    assert(run(&nxprevbat, &read) == ENOMEM);
    assert(prev.allocs == 1 && !prev.reads && !prev.outputs && !prev.frees);
    check_previous(-1, 0, EOVERFLOW);
    check_previous(0, 0, ENOENT);
    check_previous(CAP, 0, EOVERFLOW);
    check_previous(INT_MAX, 0, EOVERFLOW);
    check_previous(1, 0, 0);
    check_previous(CAP - 1, 0, 0);
    check_previous(20, EFAULT, EFAULT);
}

static void test_stages(void) {
    const struct registration *regs[] = {&nxpdc_enable, &nxglink_start, &nxucsi_start};
    int (**hooks[])(int) = {&nx_pdc_enable, &nx_glink_start, &nx_ucsi_start};
    const int starts = command.starts;
    for (size_t i = 0; i < sizeof regs / sizeof regs[0]; ++i) {
        const struct registration *reg = regs[i];
        int value = 1;
        struct sysctl_req read = {0}, write = {.newptr=&value, .newlen=sizeof value};
        assert(reg->flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
        assert(!strcmp(reg->format, "I") && run(reg, &read)==ENOTSUP);
        assert(run(reg, &write)==ENOTSUP);
        *hooks[i] = claim;
        const int before = ipcc.requests;
        uid = 501;
        for (ipcc.state=0; ipcc.state<=4; ++ipcc.state) {
            assert(!run(reg, &read) && read.old_value==ipcc.state);
            assert(run(reg, &write)==EPERM);
        }
        uid = 0;
        assert(run(reg, &write)==EIO);
        ipcc.state = 0;
        value = 2;
        assert(run(reg, &write)==EINVAL);
        value = 1;
        write.newlen--;
        assert(run(reg, &write)==EINVAL);
        write.newlen++;
        write.copyin_error = EFAULT;
        assert(run(reg, &write)==EFAULT && ipcc.requests==before);
        write.copyin_error = 0;
        ipcc.result = -EBUSY;
        assert(run(reg, &write)==EBUSY && ipcc.requests==before+1);
        ipcc.result = 0;
        assert(!run(reg, &write) && ipcc.requests==before+2 && command.starts==starts);
        *hooks[i] = NULL;
    }
}

static struct {
    int state, queries, calls, mode, result;
} adsp;
static int start_adsp(int mode) {
    if (!mode) { ++adsp.queries; return adsp.state; }
    assert(!uid && adsp.state == 1 && (mode == 1 || mode == 2));
    ++adsp.calls;
    adsp.mode = mode;
    if (!adsp.result) adsp.state = 2;
    return adsp.result;
}

static void test_adsp(void) {
    const int starts = command.starts, requests = ipcc.requests;
    const int copies = command.copies;
    int value = 2;
    struct sysctl_req read = {0}, write = {.newptr = &value, .newlen = sizeof value};
    assert(nxadsp_start.flags == (CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED));
    assert(!strcmp(nxadsp_start.format, "I"));
    uid = 0;
    assert(run(&nxadsp_start, &read) == ENOTSUP && run(&nxadsp_start, &write) == ENOTSUP);
    nx_adsp_start = start_adsp;
    uid = 501;
    for (value = 1; value <= 2; ++value) assert(run(&nxadsp_start, &write) == EPERM);
    uid = 0;
    value = 2;
    const size_t sizes[] = {0, 1, sizeof value - 1, sizeof value + 1, (size_t)-1};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        write.newlen = sizes[i];
        assert(run(&nxadsp_start, &write) == EINVAL);
    }
    write.newlen = sizeof value;
    assert(!adsp.queries && command.copies == copies);
    for (int bad = -1; bad <= 5; bad += 6) {
        adsp.state = bad;
        assert(run(&nxadsp_start, &read) == EIO && run(&nxadsp_start, &write) == EIO);
    }
    assert(command.copies == copies);
    for (adsp.state = 0; adsp.state <= 4; ++adsp.state) {
        uid = 501;
        assert(!run(&nxadsp_start, &read) && read.old_value == adsp.state);
        uid = 0;
        // In particular, reading the busy state (2) must never authorize mode 2.
        write.copy_error = ENOMEM;
        assert(run(&nxadsp_start, &write) == ENOMEM);
        write.copy_error = 0;
        write.copyin_error = EFAULT;
        assert(run(&nxadsp_start, &write) == EFAULT);
        write.copyin_error = 0;
        if (!adsp.state) assert(run(&nxadsp_start, &write) == EBUSY);
        if (adsp.state > 1) assert(run(&nxadsp_start, &write) == EALREADY);
    }
    adsp.state = 1;
    const int invalid[] = {INT_MIN, -1, 0, 3, 4, INT_MAX};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        value = invalid[i];
        assert(run(&nxadsp_start, &write) == EINVAL);
    }
    assert(!adsp.calls);
    // Exercise the other IRQ registrations with the ADSP hook present.
    // Their armed state does not grant the ADSP-only command.
    const struct registration *others[] = {
        &nxipcc_claim, &nxpdc_parent, &nxpdc_pin, &nxpdc_spi, &nxpdc_enable, &nxglink_start, &nxucsi_start
    };
    nx_ipcc_claim = nx_pdc_parent = nx_pdc_pin = nx_pdc_spi = claim;
    nx_pdc_enable = nx_glink_start = nx_ucsi_start = claim;
    ipcc.state = 1;
    value = 2;
    for (size_t i = 0; i < sizeof others / sizeof *others; ++i)
        assert(run(others[i], &write) == EINVAL && !adsp.calls);
    const int queries = ipcc.queries;
    for (int mode = 1; mode <= 2; ++mode) {
        adsp.state = 1;
        value = mode;
        const int calls = adsp.calls;
        adsp.result = -EBUSY;
        assert(run(&nxadsp_start, &write) == EBUSY && adsp.calls == calls + 1);
        assert(write.old_value == 1 && adsp.mode == mode);
        adsp.result = 0;
        assert(!run(&nxadsp_start, &write) && adsp.calls == calls + 2);
        assert(write.old_value == 1 && adsp.mode == mode);
        assert(!run(&nxadsp_start, &read) && read.old_value == 2);
        for (value = 1; value <= 2; ++value)
            assert(run(&nxadsp_start, &write) == EALREADY && adsp.calls == calls + 2);
    }
    assert(ipcc.requests == requests && ipcc.queries == queries && command.starts == starts);
}

static int ucsi_gate, ucsi_calls;
static int start_ucsi(int action) {
    if (!action) return ucsi_gate;
    assert(!uid && ((action==5 && ucsi_gate==1) || (action==6 && ucsi_gate==3)));
    ++ucsi_calls;
    ucsi_gate=2;
    return 0;
}
static void test_ucsi_notify(void) {
    nx_ucsi_start=start_ucsi;
    int value=5;
    struct sysctl_req write={.newptr=&value,.newlen=sizeof value};
    uid=501;
    ucsi_gate=1;
    assert(run(&nxucsi_start,&write)==EPERM && !ucsi_calls);
    uid=0;
    for (ucsi_gate=0;ucsi_gate<=4;++ucsi_gate) {
        if (ucsi_gate!=1) assert(run(&nxucsi_start,&write)==EBUSY && !ucsi_calls);
    }
    ucsi_gate=1;
    assert(run(&nxglink_start,&write)==EINVAL && !ucsi_calls);
    assert(!run(&nxucsi_start,&write) && ucsi_calls==1);
    assert(run(&nxucsi_start,&write)==EBUSY && ucsi_calls==1);
    value=6;
    for (ucsi_gate=0;ucsi_gate<=4;++ucsi_gate) {
        if (ucsi_gate!=3) assert(run(&nxucsi_start,&write)==EBUSY && ucsi_calls==1);
    }
    ucsi_gate=3; uid=501;
    assert(run(&nxucsi_start,&write)==EPERM && ucsi_calls==1);
    uid=0;
    assert(!run(&nxucsi_start,&write) && ucsi_calls==2);
    assert(run(&nxucsi_start,&write)==EBUSY && ucsi_calls==2);
}

int main(void) {
    test_start();
    test_ipcc();
    test_parent();
    test_spi();
    test_stages();
    test_adsp();
    test_ucsi_notify();
    test_publish();
    test_previous();
    return 0;
}
