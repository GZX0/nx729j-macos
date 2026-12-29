// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included only in the macOS TouchProbe.cpp translation unit. Both boards
// use QUP1 SE4. This path never calls the Novatek transport or bootloader.
#include "NxGoodix.h"
#include "NxTouchMouse.h"
#include "NxTouchVote.h"
#include "QcomRpmh.h"

// step, error, HID result, valid frames, invalid frames, frames with contacts,
// successful HID deliveries, SPI reads. No touch locations enter the log.
extern "C" { volatile uint32_t nx_touch_stats[8]; }
extern "C" volatile uint32_t native_hid_input_events[8];
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern "C" volatile int32_t nx_wcn_rails[6] __attribute__((weak_import));
#endif
namespace nxtouch {
static void count(unsigned i) { nx_touch_stats[i] = nx_touch_stats[i] + 1; }
static void step(unsigned value) { nx_touch_stats[0] = value; }
static void error(int value) {
    nx_touch_stats[1] = static_cast<uint32_t>(value);
    IOLog("NXTOUCH stop step=%u error=%d\n", nx_touch_stats[0], value);
}

// One opt-in attempt per boot. 0 unclaimed, 1 reserved, 2 released after
// verified cleanup. Errors are terminal. Never use this as another driver's
// lock: future writers must serialize under the same APPS lock themselves.
static int rscState;
// The ordinary GT9916R path votes once and never writes DRV2 again.
// Publish completion only after analogSupply released its lock and the
// controller answered. No new register accesses or changes to the vote.
static unsigned supplyReady;
static void publishRsc(int result) {
    __atomic_store_n(&rscState, result, __ATOMIC_RELEASE);
    IOLog("NXTOUCH RSC owner=%d\n", result);
}
static unsigned bootValue(const char *key, unsigned otherwise = 0) {
    unsigned value = otherwise;
    return PE_parse_boot_argn(key, &value, sizeof value) ? value : otherwise;
}
static bool isolated() {
    // Match the immutable probe gates in this kernel. In particular the
    // ADSP ISR and sheng WLAN can change shared IRQ_ENABLE without our lock.
    // Video is on by default, so an omitted argument must fail closed.
    constexpr const char *off[] = {"adsp", "audio", "cpufreq", "keyboard", "fingerprint",
                                   "cam", "usb", "bluetooth", "platform-sleep"};
    for (const char *key : off) if (bootValue(key)) return false;
    const unsigned touch = bootValue("nx-touch"), wifi = bootValue("wifi");
    // Only NX729J_WCN defines nx_wcn_rails. In that build wifi=1 starts a
    // read-only observer and both legacy sheng_wcn_power_* writers are off.
    return (touch == 1 || touch == 2) && !bootValue("sheng-video", 1) &&
           (!wifi || (wifi == 1 && nx_wcn_rails != nullptr));
}
struct TouchRsc {
    uintptr_t va;
    const AppsSmmuLock *guard = nullptr;
    uint64_t lease() const {
        // ready() alone accepts a missing weak lock. Require both symbols
        // and a successful acquisition on this stack, held until return.
        return guard && sm8550_apps_smmu_lock && sm8550_apps_smmu_unlock &&
               guard->ready() && __atomic_load_n(&rscState, __ATOMIC_ACQUIRE) == 1 ? 1 : 0;
    }
    uint32_t load(uint32_t off) const { return rd32(va, off); }
    bool store(uint32_t off, uint32_t v) {
        if (off != 0x1260 || v || !lease() || load(off) != 7) return false;
        wr32(va, off, 0);
        return load(off) == 0;
    }
};

// NX729J vendor DT: PM8550 L14B, fixed at 3.2 V. Use only a free active
// TCS in APPS DRV2. Do not disturb pending votes or retry an uncertain vote.
static int analogSupply(bool owner) {
    constexpr unsigned bytes = 0x20000, tcs = 2, tcsBase = 0xd00;
    Region db, rsc;
    if (!mapRegion(0x81c60000, bytes, db) || !mapRegion(0x17a20000, 0x10000, rsc)) return -2;
    auto *copy = static_cast<uint8_t *>(IOMallocData(bytes));
    if (!copy) return -2;
    for (unsigned i = 0; i < bytes; i += 4) {
        uint32_t word = rd32(db.va, i);
        memcpy(copy + i, &word, 4);
    }
    QcomRpmhResource rail = {};
    int result = qcom_cmd_db_find(copy, bytes, "ldob14", &rail);
    TouchRsc io{rsc.va};
    TouchVote<TouchRsc> vote(io);
    const bool bound = !owner || vote.bind(copy, bytes);
    IOFreeData(copy, bytes);
    if (!bound || result || !rail.address || (rail.address & 3u) || rail.address > 0xfffffff7u) return -4;
    const uint32_t version = rd32(rsc.va, 0);
    if (owner && ((version >> 16) & 255) != 3) return -4;
    const QcomRscLayout l = qcom_rsc_layout(version);
    const uint32_t regs[] = {rail.address + 8, rail.address, rail.address + 4};
    const uint32_t values[] = {7, 3200, 1};
    QcomRpmhWrite writes[24];
    unsigned n = qcom_rpmh_active_request(&l, tcs, regs, values, 3, writes, 24);
    AppsSmmuLock guard;
    io.guard = &guard;
    if (!n || !guard.ready() || (owner && !io.lease())) return -3;
    const uintptr_t base = rsc.va + tcsBase;
    const unsigned offset = l.tcs_stride * tcs;
    if (!(rd32(base, offset + l.status) & 1u) || rd32(base, offset + l.cmd_enable) ||
        (rd32(base, l.irq_status) & (1u << tcs)) || (owner && !vote.begin())) return -5;
    for (unsigned i = 0; i < n; ++i) {
        if (owner && i + 1 == n && !vote.armed()) return -6;
        wr32(base, writes[i].offset, writes[i].value);
    }
    for (unsigned i = 0; i < 2500; ++i) {
        // APPS leaves the shared TCS2 interrupt masked. Match the CPU
        // governor's completion check without enabling an unhandled IRQ.
        bool done = (rd32(base, offset + l.status) & 1u) != 0;
        if (done && (owner || !(rd32(base, l.irq_status) & (1u << tcs)))) {
            for (unsigned c = 0; c < 3; ++c)
                if (!(rd32(base, offset + c * l.cmd_stride + l.cmd_data + 4) & (1u << 16))) done = false;
        }
        if (done) {
            if (owner && !vote.completed()) return -7;
            n = qcom_rpmh_finish(&l, tcs, writes, 24);
            for (unsigned j = 0; j < n; ++j) wr32(base, writes[j].offset, writes[j].value);
            return n && (!owner || vote.restore()) ? 2 : -8;
        }
        IODelay(10);
    }
    return -7;
}

static bool power(Session &s) {
    const bool owner = bootValue("nx-rsc-owner") == 1;
    if (owner) {
        int idle = 0;
        if (!__atomic_compare_exchange_n(&rscState, &idle, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return false;
        if (!isolated()) {
            publishRsc(-1);
            return false;
        }
    }
    Region reset, io;
    if (!mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(24), 0x1000, reset) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(59), 0x1000, io)) {
        if (owner) publishRsc(-2);
        return false;
    }
    // Reset active low. Pull IRQ high and sample its level in software,
    // leaving the shared TLMM summary interrupt and other pins alone.
    const uint32_t pin = tb_pin_cfg(0, 3) | 3u;
    wr32(s.tlmmIrq.va, 0, pin);
    wr32(reset.va, 4, 0);
    wr32(reset.va, 0, pin | (1u << 9));
    wr32(io.va, 4, 2);
    wr32(io.va, 0, tb_pin_cfg(0, 0) | (1u << 9));
    IOSleep(4);
    step(5);
    const int result = analogSupply(owner); // APPS lock released before publication
    if (owner) publishRsc(result);
    if (result != 2) return false;
    IOSleep(16);
    wr32(reset.va, 4, 2);
    IOSleep(120);
    return true;
}

static bool readReg(Session &s, uint32_t address, unsigned bytes) {
    if (!bytes || bytes > 1024 || !nxgoodix::readPrefix(s.tx, address)) return false;
    memset(s.tx + 8, 0, bytes);
    count(7);
    return geni_spi_transfer(&s.spi, s.tx, s.rx, bytes + 8, 0) == 0;
}

static bool identify(Session &s, uint32_t &event) {
    const uint8_t *data = s.rx + 8;
    step(6);
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        if (!readReg(s, nxgoodix::kVersion, 28)) return false;
        if (nxgoodix::version(data, 28)) break;
        if (attempt == 3) {
            IOLog("NXTOUCH version checksum=%u pid=%02x%02x%02x%02x%02x\n",
                  unsigned(nxgoodix::checksum(data, 28)), data[10], data[11], data[12], data[13], data[14]);
            return false;
        }
        IOSleep(50);
    }
    step(7);
    if (!readReg(s, nxgoodix::kInfo, 2)) return false;
    const unsigned n = nxgoodix::le16(data);
    if (n < 64 || n > 1024 || !readReg(s, nxgoodix::kInfo, n)) return false;
    step(8);
    if (!nxgoodix::info(data, n, &event)) {
        IOLog("NXTOUCH IC info bytes=%u checksum=%u\n", n, unsigned(nxgoodix::checksum(data,n)));
        return false;
    }
    return true;
}

static void run(void *arg, wait_result_t) {
    const bool screen = reinterpret_cast<uintptr_t>(arg) == 2;
    const auto cancel = [screen]() {
        if (screen) nx_screen_cancel();
        else nx_touch_mouse_cancel();
    };
    thread_set_thread_name(current_thread(), "nx_goodix");
    IOSleep(2000);
    auto *s = static_cast<Session *>(IOMallocType(Session));
    if (!s) { error(-12); return; }
    bzero(s, sizeof *s);
    // The DMA mapping and its buffer live together for this boot, as in
    // touchThread. Never release memory that a timed-out SE may still own.
    step(2);
    if (!snapshot(*s) || !enable(*s)) { error(native_touch_error); return; }
    step(3);
    constexpr unsigned hz = 1000000;
    s->spi.poll_only = 1; // No SE interrupt handler is installed in this path.
    if (!openBus(*s, hz) || !configureClock(*s, hz)) { error(native_touch_error); return; }
    s->spi.poll_limit = 20000;
    s->tx = static_cast<uint8_t *>(IOMallocData(2 * 1032));
    if (!s->tx) { error(-12); return; }
    s->rx = s->tx + 1032;
    step(4);
    if (!power(*s)) { error(-5); return; }
    uint32_t event = 0;
    if (!identify(*s, event)) { error(-19); return; }
    __atomic_store_n(&supplyReady, 1u, __ATOMIC_RELEASE);
    step(screen ? nx_screen_stage() : 9);
    IOLog("NXTOUCH GT9916R ready clock=%llu\n", (unsigned long long)s->actualHz);
    unsigned invalid = 0, idle = 0, empty = 0;
    bool contact = false;
    for (;;) {
        IOSleep(contact ? 4 : 8);
        // Read on an asserted interrupt, with a slow fallback for missed pulses.
        if ((rd32(s->tlmmIrq.va, 4) & 1u) && ++idle < (contact ? 4u : 16u)) continue;
        idle = 0;
        if (screen) step(nx_screen_stage());
        if (!readReg(*s, event, 90)) { error(-60); break; }
        const uint8_t *data = s->rx + 8;
        if (!data[0]) {
            if (contact && ++empty >= 32) {
                cancel();
                contact = false;
            }
            continue;
        }
        empty = 0;
        nxgoodix::Point points[nxgoodix::kContacts] = {};
        unsigned n = 0;
        bool valid = nxgoodix::header(data, 8, &n) &&
                     nxgoodix::points(data + 8, n ? 8*n+2 : 0, n, points);
        // Only this one-byte status clear can be sent to the verified controller.
        if (!nxgoodix::ack(s->tx, event) || geni_spi_transfer(&s->spi, s->tx, nullptr, 6, 0)) {
            error(-61); break;
        }
        if (!valid) {
            cancel();
            contact = false;
            count(4);
            if (++invalid >= 16) { error(-62); break; }
            continue;
        }
        invalid = 0;
        count(3);
        contact = n != 0;
        if (contact) count(5);
        if (touchResting()) {
            // Never convert touches under a dark panel to a tap. A real
            // all-up frame can nevertheless rearm the next visible gesture.
            if (screen && !contact) nx_screen_rest_release();
            else cancel();
            continue;
        }
        const auto &p = points[0];
        const uint32_t before = native_hid_input_events[6];
        // The screen consumes every raw ID. Only the mouse uses a single
        // position, clamped to the last pixel fraction at the panel edge.
        const int rc = screen ? nx_screen_update(n ? points : nullptr, n)
                              : nx_touch_mouse_update(n, p.x < 17856 ? p.x : 17855,
                                                      p.y < 39680 ? p.y : 39679, p.id);
        nx_touch_stats[2] = static_cast<uint32_t>(rc);
        if (rc) {
            // Retry cancellation without discarding a checksum-valid lift.
            if (screen && !contact) nx_screen_rest_release();
            else cancel();
        } else if (native_hid_input_events[6] != before) count(6);
    }
    cancel();
}
} // namespace nxtouch

extern "C" int nx_touch_rsc_status(void) {
    return __atomic_load_n(&nxtouch::rscState, __ATOMIC_ACQUIRE);
}

extern "C" bool nx_touch_supply_ready(void) {
    return __atomic_load_n(&nxtouch::supplyReady, __ATOMIC_ACQUIRE) != 0;
}

extern "C" void nx_touch_begin(int hid, unsigned mode) {
    if ((mode != 1 && mode != 2) || nx_touch_stats[0]) return;
    nxtouch::step(1);
    nx_touch_stats[2] = static_cast<uint32_t>(hid);
    if (hid) { nxtouch::error(-1); return; }
    thread_t thread = nullptr;
    void *arg = reinterpret_cast<void *>(static_cast<uintptr_t>(mode));
    if (kernel_thread_start(nxtouch::run, arg, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else nxtouch::error(-12);
}
