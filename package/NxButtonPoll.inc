// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, SPMI bus 0 EE 0. Only the observer command for a one-byte
// EXT_READL is issued. The PMIC write window, IRQ and PDC stay unmapped.
// native_buttons_stats: [0] 4 waiting for all keys up, 5 polling, -10..-14
// failed. [2] valid samples delivered, [3] raw mask, [4,5] APIDs, [6] read
// failures, [8] last error. IRQ-related fields [1,7,9] remain zero.
#include "NxUsbObserver.h"
extern "C" int nx_keys_sample(unsigned mask, bool valid);

namespace nxbuttons {
static bool mapKeys(Window &window, uint64_t base, uint64_t size) {
    // Use the same complete aperture check as the other SPMI readers.
    // run() owns partial mappings, including a map with no valid address.
    return mapWindow(window, base, size) && nx_usb::covers(window, size);
}
static bool prepare() {
    gArb.ee = 0;
    if (!mapKeys(gCore, kCore, 0x3000)) { fail(11, -12); return false; }
    const uint32_t ver = gCore.va[0];
    if (ver < BR_VERSION_V7_MIN || ver >= BR_VERSION_V8_MIN) { fail(12, -19); return false; }
    gApids = gCore.va[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
    // The APID map starts at 0x2000. Only 0x1000 bytes remain in core.
    if (!gApids || gApids > (0x3000u - BR_APID_MAP) / 4) { fail(12, -22); return false; }
    if (!mapKeys(gCnfg, kCnfg, 0x4000)) { fail(11, -12); return false; }
    gArb.core = gCore.va;
    gArb.cnfg = gCnfg.va;
    gPon = findApid(kPonPpid);
    gGpio = findApid(kGpioPpid);
    native_buttons_stats[4] = gPon;
    native_buttons_stats[5] = gGpio;
    if (gPon < 0 || gGpio < 0 || gGpio == gPon ||
        unsigned(gPon) >= gApids || unsigned(gGpio) >= gApids) { fail(13, -2); return false; }
    const uint64_t bytes = (uint64_t(BR_OBS_APID_STRIDE) * gApids + 0xfff) & ~0xfffull;
    if (!mapKeys(gObs, kObsrvr, bytes)) { fail(11, -12); return false; }
    return true;
}

static void poll() {
    bool armed = false;
    unsigned errors = 0;
    int pending = -1;
    for (;;) {
        IOSleep(10);
        uint8_t pon = 0, gpio = 0;
        int rc = 0;
        // A timeout does not cancel an SPMI transfer. Wait for DONE on
        // that same observer instead of submitting a second command over
        // it. Discard the late data, then read both keys afresh. Never
        // turn a delayed reply into a power tap or a volume chord.
        if (pending >= 0) {
            const unsigned offset = BR_OBS_APID_STRIDE * unsigned(pending) + BR_STATUS;
            if (gObs.va[offset / 4] & BR_STATUS_DONE) pending = -1;
            else rc = 1;
        }
        if (!rc) {
            rc = br_read8(gObs.va, &gArb, gPon, kRtSts, &pon);
            if (rc == 1) pending = gPon;
        }
        if (!rc) {
            rc = br_read8(gObs.va, &gArb, gGpio, kRtSts, &gpio);
            if (rc == 1) pending = gGpio;
        }
        if (rc) {
            native_buttons_stats[6] = int32_t(uint32_t(native_buttons_stats[6]) + 1u);
            native_buttons_stats[8] = rc;
            nx_keys_sample(0, false);
            if (++errors == 8) { fail(14, rc); return; }
            continue;
        }
        errors = 0;
        unsigned mask = 0;
        if (pon & kPowerBit) mask |= kReportPower;
        if (pon & kResinBit) mask |= kReportVolumeDown;
        if (!(gpio & kGpioBit)) mask |= kReportVolumeUp;
        native_buttons_stats[3] = int32_t(mask);
        if (!armed) {
            // Ignore a held UniXNU selection key until every key is up.
            if (mask) continue;
            armed = true;
            native_buttons_stats[0] = 5;
        }
        native_buttons_stats[2] = int32_t(uint32_t(native_buttons_stats[2]) + 1u);
        rc = nx_keys_sample(mask, true);
        if (rc) native_buttons_stats[8] = rc;
    }
}

static void run(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx_keys");
    if (prepare()) poll();
    // All accesses are synchronous and confined to this thread.
    gArb = {};
    gObs.va = gCnfg.va = gCore.va = nullptr;
    OSSafeReleaseNULL(gObs.map);
    OSSafeReleaseNULL(gCnfg.map);
    OSSafeReleaseNULL(gCore.map);
    thread_terminate(current_thread());
}
} // namespace nxbuttons

// Called explicitly only after the NX729J Consumer Control service starts.
extern "C" void nx_buttons_begin(void) {
    unsigned buttons = 0, touch = 0;
    if (!PE_parse_boot_argn("buttons", &buttons, sizeof buttons) || buttons != 2 ||
        !PE_parse_boot_argn("nx-touch", &touch, sizeof touch) || touch != 2) return;
    int32_t idle = 0;
    if (!__atomic_compare_exchange_n(&native_buttons_stats[0], &idle, 4, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(nxbuttons::run, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fail(10, -12);
}
