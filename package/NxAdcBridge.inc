// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once in WifiProbe.cpp next to the existing shared EE0 accessors.
// Only nx_adc_status in ThermalProbe supplies the board and awake checks.
extern "C" int nx_adc_observe(char *text,unsigned size,bool (*awake)(void)) {
    if (!awake || !text || size<2) return -EINVAL;
    text[0]=0;
    const auto ready=[&]() {
        return awake() && __atomic_load_n(&nxWcnStackStarted,__ATOMIC_ACQUIRE) &&
               nx_wcn_dma::ready() && nx_touch_supply_ready();
    };
    if (!ready()) return -EBUSY;
    Window core{},config{},observer{};
    constexpr IOOptionBits ro=kIOMapInhibitCache|kIOMapReadOnly;
    auto mapped=[&](Window &w,uint64_t pa,unsigned bytes,IOOptionBits mode) {
        return ready() && mapWindow(w,pa,bytes,mode) && w.map && w.va &&
               w.map->getLength()>=bytes && !(reinterpret_cast<uintptr_t>(w.va)&3u);
    };
    int rc=-EIO;
    // The only writable aperture is the observer's EXT_READL command port.
    // Never map a PMIC write channel or invoke the tablet ADC driver.
    if (mapped(core,kSpmiCore,0x3000,ro) && mapped(config,kSpmiCnfg,0x4000,ro) &&
        mapped(observer,kSpmiObs,0x6000,kIOMapInhibitCache)) {
        const br_arbiter arb{core.va,config.va,0};
        const auto result=nx_adc::sample(arb,[&](int apid,uint8_t reg,uint8_t *value) {
            return br_read8(observer.va,&arb,apid,reg,value);
        },ready);
        rc=result.format(text,size,snprintf);
        if (rc<0) rc=-EOVERFLOW;
    }
    release(observer);
    release(config);
    release(core);
    if (!ready()) { text[0]=0; return -EBUSY; }
    return rc;
}
