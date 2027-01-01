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

static int nxAuditGate(const NxAuditLease &guard, unsigned &gate) {
    if (!guard.acquired || native_adsp_stats[0]) return -EBUSY;
    gate = __atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE);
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
    return nxAuditAwake() && nx_touch_supply_ready() ? 0 : -EBUSY;
}

static bool nxAuditStillReady(unsigned gate) {
    return nxAuditAwake() && !native_adsp_stats[0] &&
           gate == __atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE) && nx_touch_supply_ready();
}

// Only use the interval BEFORE the first IPCC claim. A failed launch,
// a completed rollback, or an armed PDC configuration is not an idle DSP.
// The thermal driver's independent awake check is mandatory for SPMI too.
#ifdef KERNEL
extern "C" bool nx_ac_awake(void) __attribute__((weak_import));
#endif
static bool nxBeforeClaimReady() {
#ifdef KERNEL
    if (!nx_ac_awake) return false;
#endif
    return nxAuditStillReady(1) && nx_ac_awake() &&
           !__atomic_load_n(&nxIpccTrial, __ATOMIC_ACQUIRE) &&
           !nxIpccAttached && !gIpcc.va && !nxWdogAttached && !nxRscAttached && !nxBlocked();
}
extern "C" int nx_adsp_before_claim(char *text, unsigned size,
                                    int (*sample)(char *, unsigned, bool (*)())) {
    if (!text || size < 2 || !sample) return -EINVAL;
    text[0]=0;
    NxAuditLease guard;
    if (!guard.acquired || __atomic_load_n(&nxOnlineState,__ATOMIC_ACQUIRE)!=1) return -EBUSY;
    unsigned gate=0;
    if (const int rc=nxAuditGate(guard,gate)) return rc;
    if (gate!=1 || !nx_online::digit("nx-panel",4) || !nxBeforeClaimReady()) return -EBUSY;
    const int n=sample(text,size,nxBeforeClaimReady);
    if (!nxBeforeClaimReady()) { text[0]=0; return -EBUSY; }
    if (n<=0 || unsigned(n)>=size || text[n]) { text[0]=0; return n<0?n:-EOVERFLOW; }
    return n;
}

// A running staged link permits only the existing TLMM/GCC observations
// and SMEM identity reader. Do not relax nxAuditGate or nxBeforeClaimReady.
// No worker-owned peer, ring, IPCC or regulator state is read here.
static bool nxBoardLive() {
#ifdef KERNEL
    if (!nx_ac_awake) return false;
#endif
    return __atomic_load_n(&nxOnlineState,__ATOMIC_ACQUIRE)==3 &&
           __atomic_load_n(&nxStagedState,__ATOMIC_ACQUIRE)==3 &&
           nxLinkRead(nxGlinkState)==NxComplete && nxLinkLive() && nx_ac_awake();
}
static bool nxBoardOpen(const NxAuditLease &guard) {
    return guard.acquired && nxBoardLive() && nx_online::allowed() &&
           nx_online::digit("nx-panel",4) && nxBoardLive();
}
// Passive QUP checks take no RSC, clock or IRQ ownership. Never keep the
// ADSP lease across FAT reads. Admission is serialized against the handoff,
// then the independent worker rechecks only the published liveness bits.
extern "C" bool nx_adsp_qup_live(bool admission) {
    if (!admission) return nxBoardLive();
    NxAuditLease guard;
    return nxBoardOpen(guard);
}
extern "C" int nx_adsp_observe_pads(char *text, unsigned size,
                                    int (*sample)(char *, unsigned, bool (*)())) {
    if (!text || size<2 || !sample) return -EINVAL;
    text[0]=0;
    NxAuditLease guard;
    if (!nxBoardOpen(guard)) return -EBUSY;
    const int n=sample(text,size,nxBoardLive);
    if (!nxBoardLive()) { text[0]=0; return -EBUSY; }
    if (n<=0 || unsigned(n)>=size || text[n]) { text[0]=0; return n<0?n:-EOVERFLOW; }
    return n;
}

extern "C" int nx_soc_status(char *text, unsigned size) {
    static_assert(kSmem == 0x81d00000 && kSmemSize == nx_soc::bytes, "NX729J SMEM layout");
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    NxAuditLease guard;
    unsigned gate = 0;
    if (__atomic_load_n(&nxOnlineState,__ATOMIC_ACQUIRE)==3) {
        if (!nxBoardOpen(guard)) return -EBUSY;
        gate=3;
    } else if (const int rc=nxAuditGate(guard,gate)) return rc;
    const auto ready = [gate]() { return gate==3 ? nxBoardLive() : nxAuditStillReady(gate); };
    if (!ready()) return -EBUSY;
    Window obs{};
    if (!mapWindow(obs, kSmem, kSmemSize, kIOMapInhibitCache | kIOMapReadOnly) ||
        !obs.map || obs.map->getLength() != kSmemSize) {
        unmap(obs);
        return -EIO;
    }
    nx_soc::Identity id{};
    const bool stable = nx_soc::observe([&](uint32_t at, uint32_t &word) {
        if ((at & 3) || at >= kSmemSize || !ready()) return false;
        word = rd(obs, at);
        return true;
    }, id);
    unmap(obs);
    if (!ready()) return -EBUSY;
    if (!stable) return -EIO;
    const int n = snprintf(text, size,
        "SOC fmt=%u id=%u rev=%u.%u hw=%u ver=%u sub=%u mtp=%u applied=0",
        id.format, id.soc, id.revision >> 16, id.revision & 65535u, id.platform,
        id.version, id.subtype, unsigned(id.mtp()));
    return n > 0 && unsigned(n) < size ? n : -EOVERFLOW;
}

// The manual online profile can check CONFIG without taking the shared
// interrupt or draining RECV_ID. No IPCC mapping for the daily profile.
template<class Ready> static int nxIpccPreflight(Ready ready, uint32_t *candidate = nullptr) {
    if (!ready()) return -EBUSY;
    Window w{};
    if (!mapWindow(w, kIpcc, 0x1000, kIOMapInhibitCache | kIOMapReadOnly)) return -EIO;
    const uint32_t a = ready() ? rd(w, QCOM_IPCC_CONFIG) : UINT32_MAX;
    const uint32_t b = ready() ? rd(w, QCOM_IPCC_CONFIG) : UINT32_MAX;
    unmap(w);
    if (!ready() || a != b) return -EBUSY;
    if (a == UINT32_MAX) return -EIO;
    // A manual online start may retain a candidate, never a write grant.
    // Keep the public probe read-only and report its actual inherited mode.
    if (candidate) { *candidate = a; return 0; }
    return a & QCOM_IPCC_CLEAR_ON_RECV_RD ? -ENOTSUP : 0;
}

static int nxAuditStatus(char *text, unsigned size, bool pdcOnly) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    NxAuditLease guard;
    unsigned gate = 0;
    if (const int rc = nxAuditGate(guard, gate)) return rc;
    nx_adsp::IrqSurvey first{}, last{};
    const auto ready = [gate]() { return nxAuditStillReady(gate); };
    if (!nxScanIrqs(first, ready)) return -EBUSY;
    Window obs{};
    if (pdcOnly) {
        if ((first.unknown() | first.conflict()) & 4u) return -EBUSY;
        NxPdcSample route{};
        const int rc = nxReadPdc6(route, true, ready);
        if (rc && (rc != -EIO || (!route.error && !route.spiError))) return rc;
        if (!nxScanIrqs(last, ready) || !first.same(last)) return -EBUSY;
        // Even a valid readback cannot rule out read-as-zero registers.
        // Do not export the other 31 pins in a legacy enable word.
        const char *spi = route.level < 0 ? "" : route.level ? " spi_level=1" : " spi_level=0";
        int n;
        if (route.error) {
            n = snprintf(text, size, "PDC6 error=%s wdog=%02x applied=0", route.error, last.flags[2]);
        } else if (route.spiError) {
            n = snprintf(text, size, "PDC6 version=%x type_bits=%d enable_bit=%d wdog=%02x "
                         "spi_level=na spi_error=%s applied=0", route.version, route.pin.trigger,
                         route.pin.enabled, last.flags[2], route.spiError);
        } else {
            n = snprintf(text, size, "PDC6 version=%x type_bits=%d enable_bit=%d wdog=%02x%s v30_reset=%u applied=0",
                         route.version, route.pin.trigger, route.pin.enabled,
                         last.flags[2], spi, unsigned(route.reset));
        }
        return n > 0 && unsigned(n) < size ? n : -EOVERFLOW;
    }
    if (!mapWindow(obs, kRscDrv, 0x2000, kIOMapInhibitCache | kIOMapReadOnly)) {
        unmap(obs);
        return -EIO;
    }
    nx_wcn::Drv2Snapshot d{};
    const auto state = nx_wcn::observeDrv2([&](uint32_t off, uint32_t &value) {
        if ((off & 3u) || off >= 0x2000 || !ready()) return false;
        value = rd(obs, off);
        return ready();
    }, d);
    unmap(obs);
    const char *ack = "";
    // The normal conflict mask still counts our reserved handler. Distinguish
    // this one owner only with the complete masked route and a live claim.
    const bool held = gate == 1 && d.version && nxIpccPrimed() && nxIpccAttached &&
                      gIpcc.va && first.matches(2, 2);
    if (gate == 1 && d.version && (held || !((first.unknown() | first.conflict()) & 2u))) {
        const int rc = nxIpccPreflight(ready);
        if (rc == -EBUSY) return rc;
        ack = !rc ? " ipcc_ack=explicit" : rc == -ENOTSUP ? " ipcc_ack=read" : " ipcc_ack=na";
    }
    if (!nxScanIrqs(last, ready) || !first.same(last)) return -EBUSY;
    if (!d.version) return state == nx_wcn::Drv2State::Changed ? -EBUSY : -EIO;
    const int n = snprintf(text, size,
        "ADSP rsc=%02x ipcc=%02x wdog=%02x conflict=%x unknown=%x pdc6=unchecked "
        "drv2=%d issues=%x irq=%x/%x wait=%x/%x/%x commands=%u xo=unknown%s%s applied=0",
        last.flags[0], last.flags[1], last.flags[2], last.conflict(), last.unknown(),
        int(state), d.issues, d.irqEnable, d.irqStatus, d.tcs[0].wait, d.tcs[1].wait, d.tcs[2].wait,
        unsigned(d.config >> 27), ack, held ? " ipcc_held=1" : "");
    return n > 0 && unsigned(n) < size ? n : -EOVERFLOW;
}

extern "C" int nx_adsp_status(char *text, unsigned size) { return nxAuditStatus(text, size, false); }
static int nxDirectStatus(char *, unsigned);
extern "C" int nx_pdc_status(char *text, unsigned size) {
    if (__atomic_load_n(&nxOnlineState, __ATOMIC_ACQUIRE) == 4) return nxDirectStatus(text, size);
    return nxAuditStatus(text, size, true);
}
