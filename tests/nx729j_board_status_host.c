// SPDX-License-Identifier: MIT
// Replace the XNU registration and weak symbols, leaving the handler intact.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static struct samples {
    uint32_t wifi[29], uart[4], wcn[7], failure[9];
    int32_t adsp[16], tcs, fw[6], rails[6], gcc[6], amss, spmi[32], usb[11], wire[23], port[7];
    uint64_t writes, errors, failures;
} input;
static unsigned missing;
// &*p is defined for null pointers and emulates an unresolved weak import.
#define SAMPLE(n, field) (*(missing == (n) ? NULL : &input.field))
#define native_wifi_stats SAMPLE(1, wifi)
#define nx_bt_uart_pins SAMPLE(2, uart)
#define nx_wcn_pins SAMPLE(3, wcn)
#define native_adsp_stats SAMPLE(4, adsp)
#define native_data_persist_writes SAMPLE(5, writes)
#define native_data_persist_errors SAMPLE(6, errors)
#define native_ufs_block_failures SAMPLE(7, failures)
#define nx_rsc_sample SAMPLE(8, tcs)
#define nx_adsp_preflight SAMPLE(9, fw)
#define nx_wcn_rails SAMPLE(10, rails)
#define nx_wcn_gcc SAMPLE(11, gcc)
#define nx_wifi_amss_status SAMPLE(12, amss)
#define nx_wcn_spmi SAMPLE(13, spmi)
#define nx_usb_handoff SAMPLE(14, usb)
#define nx_usb_wire SAMPLE(15, wire)
#define nx_typec SAMPLE(16, port)
#define nx_rsc_failure SAMPLE(20, failure)
static int32_t acm_state[7], vset[6], drv2[10];
#define nx_wcn_vset (*(missing == 18 ? NULL : &vset))
#define nx_wcn_drv2 (*(missing == 19 ? NULL : &drv2))
#define nx_acm_status (*(missing == 17 ? NULL : &acm_state))

static int preflight = -1;  // absent unless a test supplies a boot argument
static int PE_parse_boot_argn(const char *name, void *value, size_t size) {
    assert(!strcmp(name, "nx-acm-preflight") && value && size == sizeof(unsigned));
    if (preflight < 0) return 0;
    const unsigned arg = (unsigned)preflight;
    memcpy(value, &arg, size);
    return 1;
}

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
#include "BoardStatus.inc"

static void check(const char *expected, int error) {
    struct request req = {expected, 0, error};
    struct samples before;
    memcpy(&before, &input, sizeof before);
    assert(handler(NULL, NULL, 0, &req) == error);
    assert(req.calls == (expected != NULL));
    assert(!memcmp(&before, &input, sizeof input));
}

int main(void) {
    assert(!strcmp(path, "_kern.rm8") && !strcmp(type, "A") && *description);
    // Distinct fields and pins catch index shifts between groups.
    input = (struct samples){
        .wifi = {[0] = 2, [3] = 0x80000000, [4] = 0x13c},
        .uart = {0x101, 0x10202, 0x20303, 0x30004},
        .wcn = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70},
        .gcc = {-1, -1, -1, -1, -1, -1},
        .adsp = {2, -4, 99, 7, 12, 13, 14}, .tcs = 5, .writes = 123, .errors = 45, .failures = 67,
    };
    for (missing = 1; missing <= 7; ++missing) check(NULL, ENOTSUP);
    missing = 0;
#define HEADER "NX729J data writes=123 errors=45 read_errors=67\n" \
        "adsp st=2 err=-4 slave=7 items=c aoss=d rsc=e tcs=5\n"
#define BASE HEADER \
        "wcn st=2 gdsc=80000000 off=13c\n" \
        "bt76-79 101 10202 20303 30004\n" \
        "wcn80-83 10 20 30 40  pcie94-96 50 60 70\n"
#define INACTIVE "fw st=0 err=0 dtb_kib=-1 dsp_kib=-1 lcx=-1 lmx=-1"
#define NO_GCC "\ngcc pcie=-1/-1 usb=-1/-1 reset=-1 off=-1 amss=0"
#define GCC_SAMPLE "\ngcc pcie=1/2 usb=0/3 reset=1 off=29 amss="
#define GCC GCC_SAMPLE "0"
#define NO_RAILS "\nrails st=0 err=0 wcn=0 guard=0 pcie=0 tcs0=-1" NO_GCC
    const char valid[] = BASE INACTIVE NO_RAILS;
    check(valid, 0);
    const int32_t acm[] = {2,2,2,0,2,3,3};
    memcpy(acm_state, acm, sizeof acm);
#define ACM "\nacm st=2 sid=2 iso=2 active=0 vbus=2 map=3 phase=3"
    check(BASE INACTIVE NO_RAILS ACM, 0);
    input.port[0] = -2;
    check(BASE INACTIVE NO_RAILS "\nport st=-2 model=0 kind=0 own=0 sink=0 sm=0 misc=0" ACM, 0);
    input.port[0] = 0;
    missing = 17;
    check(valid, 0);
    missing = 0;
    memset(acm_state, 0, sizeof acm_state);
    check(valid, ENOMEM);  // Forward SYSCTL_OUT failures to the reader.
    const int32_t domains[6] = {1, 2, 0, 3, 1, 29};
    memcpy(input.gcc, domains, sizeof domains);
    // The pin/GCC snapshot may be complete while cmd-db is still pending.
    check(BASE INACTIVE "\nrails st=0 err=0 wcn=0 guard=0 pcie=0 tcs0=-1" GCC, 0);
    input.rails[0] = 1; input.rails[2] = 63;
    check(BASE INACTIVE "\nrails st=1 err=0 wcn=0 guard=0 pcie=0 tcs0=-1" GCC, 0);
    input.rails[0] = 2; input.rails[3] = 63; input.rails[4] = 7; input.rails[5] = 1;
    check(BASE INACTIVE "\nrails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1" GCC, 0);
    input.amss = 6008896;
    check(BASE INACTIVE "\nrails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1" GCC_SAMPLE "6008896", 0);
#define KIWI BASE INACTIVE "\nrails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1" GCC_SAMPLE "6008896"
    const int32_t spmi[32] = {1, 511, 0, 128, 2, 1, 2, 3, 4, 5, 6, 7, 8, 0x800001, 0x205,
        0, 0x1d4, 0x301, 0x402, 0x303, 0x304, 0x305, 0x306, 0x407, 0x408, 0x1010};
    memcpy(input.spmi, spmi, sizeof spmi);
    check(KIWI "\nspmi st=1 ok=0 fail=0 en=0 reg=0 sel=0/0/0/0/0/0/0/0 clk=0/0", 0);
    input.spmi[0] = 2;
#define PAGES KIWI "\nspmi st=2 ok=1ff fail=0 en=80 reg=2 sel=1/2/3/4/5/6/7/8 clk=800001/205" \
        "\npages err=0 own=1d4 type=301/402/303/304/305/306/407/408/1010"
    check(PAGES, 0);
    const int32_t usb[11] = {1, 0xa00, 0, 7, 3, 0x33310000, 0x2000, 0x408002, (int32_t)0x80000000, 0, 0x210005};
    memcpy(input.usb, usb, sizeof usb);
    check(PAGES "\nusb st=1 off=a00 reset=0 pipe=7 ref=3 id=33310000 ctl=2000 hw=408002 dev=80000000 status=0 cap=210005", 0);
    input.usb[0] = 2; input.usb[8] = 0; input.usb[9] = 0x400000;
#define USB "\nusb st=2 off=a00 reset=0 pipe=7 ref=3 id=33310000 ctl=2000 hw=408002 dev=0 status=400000 cap=210005"
#define LINK PAGES USB
    check(LINK, 0);
    input.spmi[31] = 0x10003;
    const int32_t wire[23] = {2, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, -4, 0x400, 15, 16, 17,
                              18, 19, 0, (int32_t)0x80000040, 19};
    memcpy(input.wire, wire, sizeof wire);
#define WIRE(aux) "\nwire st=2 aux=" aux " gsts=0 hw=2/3/4 evt=5 q=6/7/8" \
              "\nfifo tx=9/a/b rx=c\nsid st=-4 cr=400 id=f/10/11 pick=18/19/0 match=80000040/13"
#define EXTRA WIRE("10003")
    check(LINK EXTRA, 0);
    // A preflight boot explicitly disables Wi-Fi. Only mode 1 may reveal USB
    // samples without WCN pages. Do not reuse the latched SPMI aux word.
#define QUIET HEADER "wcn st=0 gdsc=0 off=0\nbt76-79 0 0 0 0\nwcn80-83 0 0 0 0  pcie94-96 0 0 0\n" \
        INACTIVE "\nrails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1" NO_GCC
    input.wifi[0] = 0;
    check(QUIET, 0);
    preflight = 0;
    check(QUIET, 0);
    preflight = 2;
    check(QUIET, 0);
    preflight = 1;
    check(QUIET USB WIRE("0"), 0);
    missing = 15;
    check(QUIET USB, 0);
    missing = 14;
    check(QUIET, 0);
    missing = 0;
    preflight = -1;
    input.wifi[0] = 2;
    const int32_t s4[] = {-10, 0x1c11, 1304, 1304, (int32_t)0x87878f87, 128};
    const int32_t rsc[] = {-6, 0x104, -1, (int32_t)0x80008000, 1, 6, 0, 0, 7, 0x30000};
#define VSET "\nvset st=-10 kind=1c11 req=1304 applied=1304 status=87878f87 en=80"
#define DRV2 "\ndrv2 st=-6 issues=104 off=ffffffff cfg=80008000 irq=1/6 wait=0/0/7 ver=30000"
    memcpy(vset, s4, sizeof s4);
    memcpy(drv2, rsc, sizeof rsc);
    check(LINK EXTRA VSET DRV2, 0);
    missing = 18;
    check(LINK EXTRA DRV2, 0);
    missing = 19;
    check(LINK EXTRA VSET, 0);
    missing = 0;
    vset[0] = drv2[0] = 0;
    const int32_t port[] = {2, 0x5147, 0x2ae, 1, 4, 0x20, 0x2b};
    memcpy(input.port, port, sizeof port);
    check(LINK EXTRA "\nport st=2 model=5147 kind=2ae own=1 sink=4 sm=20 misc=2b", 0);
    missing = 16;
    check(LINK EXTRA, 0);
    missing = 0;
    input.port[0] = 0;
    input.spmi[26] = (int32_t)0x80800548; input.spmi[27] = (int32_t)0x81800548;
    input.spmi[28] = 2; input.spmi[29] = 3;
    check(LINK "\ns4g first=80800548 second=81800548 checks=2 err=3 last=0" EXTRA, 0);
    input.spmi[29] = 0; input.spmi[30] = input.spmi[26];
    check(LINK "\ns4g first=80800548 second=81800548 checks=2 err=0 last=80800548" EXTRA, 0);
    missing = 15;
    check(LINK, 0);
    missing = 0;
    input.wire[0] = 0;
    check(LINK, 0);
    input.wire[0] = 2;
    missing = 14;
    check(PAGES, 0);
    missing = 0;
    input.wire[0] = 0;
    input.spmi[0] = -4; input.spmi[1] = 0x1ef; input.spmi[2] = 0x10; input.spmi[15] = 5 << 12;
    input.usb[0] = -2; input.usb[2] = 2; input.usb[4] = 0;
    input.usb[5] = input.usb[6] = input.usb[7] = input.usb[9] = input.usb[10] = 0;
    check(KIWI "\nspmi st=-4 ok=1ef fail=10 en=80 reg=2 sel=1/2/3/4/5/6/7/8 clk=800001/205"
          "\npages err=5000 own=1d4 type=301/402/303/304/305/306/407/408/1010"
          "\nusb st=-2 off=a00 reset=2 pipe=7 ref=0 id=0 ctl=0 hw=0 dev=0 status=0 cap=0", 0);
    missing = 13;
    check(KIWI, 0);
    input.spmi[0] = 0;
    missing = 12;
    check(BASE INACTIVE "\nrails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1" GCC, 0);
    input.amss = 0;
    missing = 11;
    check(BASE INACTIVE "\nrails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1" NO_GCC, 0);
    missing = 0;
    input.rails[0] = -2; input.rails[1] = -3; input.rails[3] = 15;
    check(BASE INACTIVE "\nrails st=-2 err=-3 wcn=3f guard=f pcie=7 tcs0=1" GCC, 0);
    missing = 10;
    check(BASE INACTIVE "\nrails st=0 err=0 wcn=0 guard=0 pcie=0 tcs0=-1" GCC, 0);
    for (unsigned i = 0; i < 6; ++i) input.gcc[i] = -1;
    missing = 0;
    input.rails[0] = 0;
    input.fw[0] = 1;
    input.fw[2] = 12;
    check(BASE "fw st=1 err=0 dtb_kib=-1 dsp_kib=-1 lcx=-1 lmx=-1" NO_RAILS, 0);
    input.fw[0] = 2; input.fw[3] = 66048; input.fw[4] = 6; input.fw[5] = 7;
    check(BASE "fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=6 lmx=7" NO_RAILS, 0);
    input.fw[0] = -2; input.fw[1] = -12; input.fw[3] = -1;
    check(BASE "fw st=-2 err=-12 dtb_kib=12 dsp_kib=-1 lcx=6 lmx=7" NO_RAILS, 0);
    missing = 9;
    check(valid, 0);
    input.fw[0] = 0;
    input.adsp[0] = 0;
    missing = 8;
    memcpy(input.gcc, domains, sizeof domains);  // Hidden unless the WCN snapshot is published.
    const int stages[] = {0, 1, 3, 17, -1, -7, INT32_MIN, INT32_MAX};
    for (unsigned i = 0; i < sizeof stages / sizeof stages[0]; ++i) {
        input.wifi[0] = (uint32_t)stages[i];
        char expected[512];
        int n = snprintf(expected, sizeof expected,
            "NX729J data writes=123 errors=45 read_errors=67\n"
            "adsp st=0 err=-4 slave=-1 items=c aoss=d rsc=e tcs=-1\n"
            "wcn st=%d gdsc=0 off=0\n"
            "bt76-79 0 0 0 0\n"
            "wcn80-83 0 0 0 0  pcie94-96 0 0 0\n"
            INACTIVE NO_RAILS, stages[i]);
        assert(n > 0 && (size_t)n < sizeof expected);
        check(expected, 0);
        memcpy(drv2, rsc, sizeof rsc);
        if (stages[i] == 17) {
            assert((size_t)n + sizeof DRV2 <= sizeof expected);
            memcpy(expected + n, DRV2, sizeof DRV2);
        }
        check(expected, 0);
        drv2[0] = 0;
    }
    missing = 0;
    // The failure is appended after the wireless handoff. Its data words
    // alone must never expose a row before the step is published.
    input.wifi[0] = 17;
    input.adsp[0] = -7; input.adsp[1] = -5; input.adsp[3] = -1;
    input.adsp[4] = 0x30c; input.adsp[5] = 0x1704; input.adsp[6] = 0x30000;
    input.tcs = 1;
    const int32_t fw[] = {2, 0, 12, 66048, 7, 4};
    const int32_t wait[] = {-9, 5, -1, (int32_t)0x800c8104, 1, 0, 1, 0, 7, 0x30000};
    const uint32_t failure[] = {0, 0x18407, 3, 2, 1, 0x10101, UINT32_MAX, 0xfc4, 0x1010000};
    memcpy(drv2, wait, sizeof wait);
    memcpy(input.fw, fw, sizeof fw);
    memcpy(input.failure, failure, sizeof failure);
#define ADSP_RAILS "NX729J data writes=123 errors=45 read_errors=67\n" \
        "adsp st=-7 err=-5 slave=-1 items=30c aoss=1704 rsc=30000 tcs=1\n" \
        "wcn st=17 gdsc=0 off=0\nbt76-79 0 0 0 0\nwcn80-83 0 0 0 0  pcie94-96 0 0 0\n" \
        "fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4" NO_RAILS \
        "\ndrv2 st=-9 issues=5 off=ffffffff cfg=800c8104 irq=1/0 wait=1/0/7 ver=30000"
    check(ADSP_RAILS, 0);
    input.failure[0] = 7;
    missing = 20;
    check(ADSP_RAILS, 0);
    missing = 0;
    check(ADSP_RAILS "\ntcs1 step=7 votes=18407 irq=3/2 status=1 cmd=10101/ffffffff off=fc4 value=1010000", 0);
    drv2[0] = 0;
    memset(&input, 0xff, sizeof input);
    input.failure[0] = 0;
    input.spmi[0] = 0;
    input.wifi[0] = 2;
    input.adsp[0] = input.adsp[1] = input.adsp[3] = INT32_MIN;
    for (unsigned i = 0; i < 6; ++i) input.fw[i] = input.gcc[i] = INT32_MIN;
    check("NX729J data writes=18446744073709551615 errors=18446744073709551615 read_errors=18446744073709551615\n"
          "adsp st=-2147483648 err=-2147483648 slave=-2147483648 items=ffffffff aoss=ffffffff rsc=ffffffff tcs=-1\n"
          "wcn st=2 gdsc=ffffffff off=ffffffff\n"
          "bt76-79 ffffffff ffffffff ffffffff ffffffff\n"
          "wcn80-83 ffffffff ffffffff ffffffff ffffffff  pcie94-96 ffffffff ffffffff ffffffff\n"
          "fw st=-2147483648 err=-2147483648 dtb_kib=-2147483648 dsp_kib=-2147483648 lcx=-2147483648 lmx=-2147483648\n"
          "rails st=-1 err=-1 wcn=ffffffff guard=ffffffff pcie=ffffffff tcs0=-1\n"
          "gcc pcie=-2147483648/-2147483648 usb=-2147483648/-2147483648 reset=-2147483648 off=-2147483648 amss=-1", 0);
    return 0;
}
