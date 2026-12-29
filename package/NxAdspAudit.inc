// SPDX-License-Identifier: BSD-2-Clause-Patent
// One explicit NX729J observation. Keep independent of the ADSP worker,
// command database cache and wireless ownership handoff. PDC access is
// separate from the RSC probe, and requires the watchdog line to be quiet.
static unsigned nxAuditBusy;
struct NxAuditLease {
    bool acquired = !__atomic_exchange_n(&nxAuditBusy, 1u, __ATOMIC_ACQUIRE);
    ~NxAuditLease() { if (acquired) __atomic_store_n(&nxAuditBusy, 0u, __ATOMIC_RELEASE); }
};
static_assert(nx_adsp::IrqSurvey::ids[0] == 32 + kSpiRsc && nx_adsp::IrqSurvey::ids[1] == 32 + kSpiIpcc,
              "NX729J IRQ plan must match the ADSP driver");

static int nxAuditStatus(char *text, unsigned size, bool pdcOnly) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    NxAuditLease guard;
    if (!guard.acquired || native_adsp_stats[0]) return -EBUSY;
    const unsigned gate = __atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE);
    if (gate > 1) return -EBUSY;
    if (gate == 1) {
        if (!nx_online::allowed()) return -ENOTSUP;
    } else {
        struct Setting { const char *name; char value; };
        constexpr Setting profile[] = {
            {"adsp",'0'}, {"buttons",'2'}, {"nx-touch",'2'}, {"nx-panel",'4'}, {"wifi",'5'},
            {"nx-dma",'1'}, {"nx-wcn-power",'1'}, {"native-ufs-root",'1'}, {"platform-sleep",'0'},
            {"thermal",'0'}, {"cam",'0'}, {"usb",'0'}
        };
        for (const auto &arg : profile) {
            char value[3] = {};
            if (!PE_parse_boot_arg_str(arg.name, value, sizeof value) ||
                value[0] != arg.value || value[1]) return -ENOTSUP;
        }
    }
    if (!nx_touch_supply_ready()) return -EBUSY;
    nx_adsp::IrqSurvey first{}, last{};
    if (!first.scan(armcpu_nx_adsp_irq)) return -EBUSY;
    Window obs{};
    if (pdcOnly) {
        using Pin = nx_adsp::Pdc6;
        if ((first.unknown() | first.conflict()) & 4u) return -EBUSY;
        if (!mapWindow(obs, 0xb220000, 0x2000, kIOMapInhibitCache | kIOMapReadOnly)) {
            unmap(obs);
            return -EIO;
        }
        // Only v3 has been reviewed here. Do not infer the layout from
        // a default-zero or an inaccessible version register.
        const uint32_t ver = rd(obs, Pin::versionOffset);
        if (ver >> 16 != 3) { unmap(obs); return -ENOTSUP; }
        const bool legacy = ver < Pin::perPinEnable;
        const uint32_t cfg = rd(obs, Pin::configOffset);
        const uint32_t bank = legacy ? rd(obs, Pin::bankOffset) : 0;
        const bool same = rd(obs, Pin::versionOffset) == ver && rd(obs, Pin::configOffset) == cfg &&
                          (!legacy || rd(obs, Pin::bankOffset) == bank);
        unmap(obs);
        if (!same || !last.scan(armcpu_nx_adsp_irq) || !first.same(last) || native_adsp_stats[0] ||
            gate != __atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE)) return -EBUSY;
        const auto pin = Pin::decode(ver, cfg, bank);
        if (pin.trigger < 0 || pin.enabled < 0) return -EIO;
        // Even a valid readback cannot rule out read-as-zero registers.
        // Do not export the other 31 pins in a legacy enable word.
        const int n = snprintf(text, size, "PDC6 version=%x type_bits=%d enable_bit=%d wdog=%02x applied=0",
                               ver, pin.trigger, pin.enabled, last.flags[2]);
        return n > 0 && unsigned(n) < size ? n : -EOVERFLOW;
    }
    if (!mapWindow(obs, kRscDrv, 0x2000, kIOMapInhibitCache | kIOMapReadOnly)) {
        unmap(obs);
        return -EIO;
    }
    nx_wcn::Drv2Snapshot d{};
    const auto state = nx_wcn::observeDrv2([&](uint32_t off, uint32_t &value) {
        if ((off & 3u) || off >= 0x2000) return false;
        value = rd(obs, off);
        return true;
    }, d);
    unmap(obs);
    if (!last.scan(armcpu_nx_adsp_irq) || !first.same(last) || native_adsp_stats[0] ||
        gate != __atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE)) return -EBUSY;
    if (!d.version) return state == nx_wcn::Drv2State::Changed ? -EBUSY : -EIO;
    const int n = snprintf(text, size,
        "ADSP rsc=%02x ipcc=%02x wdog=%02x conflict=%x unknown=%x pdc6=unchecked "
        "drv2=%d issues=%x irq=%x/%x wait=%x/%x/%x commands=%u xo=unknown applied=0",
        last.flags[0], last.flags[1], last.flags[2], last.conflict(), last.unknown(),
        int(state), d.issues, d.irqEnable, d.irqStatus, d.tcs[0].wait, d.tcs[1].wait, d.tcs[2].wait,
        unsigned(d.config >> 27));
    return n > 0 && unsigned(n) < size ? n : -EOVERFLOW;
}

extern "C" int nx_adsp_status(char *text, unsigned size) { return nxAuditStatus(text, size, false); }
extern "C" int nx_pdc_status(char *text, unsigned size) { return nxAuditStatus(text, size, true); }
