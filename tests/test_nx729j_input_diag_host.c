// SPDX-License-Identifier: MIT
// Stand-ins for the actual read-only sysctl's software data sources.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static struct samples {
    uint32_t touch[8], events[8], swap[16], off, transfers, power[3];
    int32_t buttons[10];
    int status;
} input;
static unsigned missing;
#define SAMPLE(n, field) (*(missing == (n) ? NULL : &input.field))
#define nx_touch_stats SAMPLE(1, touch)
#define native_buttons_stats SAMPLE(2, buttons)
#define native_hid_input_events SAMPLE(3, events)
#define native_legacy_panel_off SAMPLE(4, off)
#define native_legacy_swapstat SAMPLE(5, swap)
#define native_legacy_transfer_calls SAMPLE(6, transfers)
#define native_legacy_transfer_status SAMPLE(7, status)
#define nx_power_key_stats SAMPLE(8, power)

struct request { const char *expected; unsigned calls; int error; };
static int capture(struct request *req, const char *text, size_t length) {
    assert(req->expected && !req->calls++);
    assert(length == strlen(req->expected) + 1);
    assert(!memcmp(text, req->expected, length));
    return req->error;
}
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct request *req)
#define SYSCTL_OUT capture
#define BDE_DC
enum { CTLTYPE_STRING = 1, CTLFLAG_RD = 2, CTLFLAG_LOCKED = 4, CTLFLAG_WR = 8, CTLFLAG_RW = 10 };
#define SYSCTL_PROC(parent, oid, key, flags, ptr, arg, fn, fmt, desc) \
    _Static_assert((flags) == (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED), "read-only string"); \
    static const char path[] = #parent "." #key; \
    static const char type[] = fmt; \
    static const char *const description = desc; \
    static int (*const handler) SYSCTL_HANDLER_ARGS = fn
#include "InputDiag.inc"

static void check(const char *expected, int error) {
    struct request req = {expected, 0, error};
    struct samples before;
    memcpy(&before, &input, sizeof before);
    assert(handler(NULL, NULL, 0, &req) == error);
    assert(req.calls == (expected != NULL));
    assert(!memcmp(&before, &input, sizeof before));
}

int main(void) {
    assert(!strcmp(path, "_kern.nxinput") && !strcmp(type, "A") && *description);
    for (missing = 1; missing <= 8; ++missing) check(NULL, ENOTSUP);
    missing = 0;
    check("touch step=0 err=0 hid=0 frames=0 bad=0 contact_frames=0 sent=0 reads=0\n"
          "keys st=0 samples=0 reports=0 readerr=0 err=0\n"
          "display off=0 validated=0 copy=0 blank=0 retired=0 transfers=0 err=0\n"
          "power down=0 up=0 wake_requests=0", 0);

    input = (struct samples){
        .touch = {11, (uint32_t)-2, (uint32_t)-3, 104, 5, 36, 27, 109},
        .buttons = {5, 994, 202, 7, 995, 996, 6, 997, -8, 998},
        .events = {991, 992, 993, 994, 995, 15, 997, 998},
        .swap = {301, 902, 903, 904, 905, 906, 907, 208, 9, 910, 911, 112, 913, 914, 915, 916},
        .off = 1, .transfers = 101, .status = -10,
        .power = {17, 16, 2},
    };
    const char expected[] = "touch step=11 err=-2 hid=-3 frames=104 bad=5 contact_frames=36 sent=27 reads=109\n"
                            "keys st=5 samples=202 reports=15 readerr=6 err=-8\n"
                            "display off=1 validated=301 copy=208 blank=9 retired=112 transfers=101 err=-10\n"
                            "power down=17 up=16 wake_requests=2";
    check(expected, 0);
    // Current button state and private controller IDs must not affect output.
    input.buttons[3] = input.buttons[4] = input.buttons[5] = 0;
    check(expected, 0);
    check(expected, ENOMEM);

    memset(&input, 0xff, sizeof input);
    input.touch[1] = input.touch[2] = (uint32_t)INT32_MIN;
    input.buttons[0] = input.buttons[8] = input.status = INT32_MIN;
    check("touch step=4294967295 err=-2147483648 hid=-2147483648 frames=4294967295 bad=4294967295 "
          "contact_frames=4294967295 sent=4294967295 reads=4294967295\n"
          "keys st=-2147483648 samples=4294967295 reports=4294967295 readerr=4294967295 err=-2147483648\n"
          "display off=4294967295 validated=4294967295 copy=4294967295 blank=4294967295 "
          "retired=4294967295 transfers=4294967295 err=-2147483648\n"
          "power down=4294967295 up=4294967295 wake_requests=4294967295", 0);
    return 0;
}
