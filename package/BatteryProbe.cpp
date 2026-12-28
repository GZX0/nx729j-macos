// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starts the battery power source (ShengBattery.cpp) whenever the audio DSP runs (adsp=2: the values come from the DSP's battery
// manager); battery=0 leaves it off, battery=1 asks for it without the DSP argument. It registers that file's classes with the
// kernel's module (its static initializer, which the build takes out of __mod_init_func), then creates the service, which is published
// once the first refresh is complete.
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_battery_static_init(void) __asm__("__GLOBAL__sub_I_ShengBattery.cpp");
extern "C" void sheng_battery_start(void);
#if defined(NX729J_ADSP) && NX729J_ADSP
extern "C" void nx_power_source_start(void);
// The normal board probe runs before the ADSP thread. GLINK may take
// minutes to come up. Do not start a publisher or its timer before that.
static unsigned nxPublisherReady;
extern "C" void nx_battery_channel_registered(void) {
    if (__atomic_exchange_n(&nxPublisherReady, 0u, __ATOMIC_ACQ_REL))
        nx_power_source_start();
}
#endif
// See ShengBattery.cpp for the meaning of each entry.
extern "C" {volatile int32_t native_battery_stats[16];}

#if defined(NX729J_ADSP) && NX729J_ADSP
// Shared by the isolated boot option and the manually authorized online
// publisher. Never execute module initializers twice, even after a failure.
extern "C" bool nx_register_battery_class(void) {
    static unsigned attempted;
    if (__atomic_exchange_n(&attempted, 1u, __ATOMIC_ACQ_REL)) return false;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_battery_stats[0] = -10; return false;}
    native_battery_static_init();
    if (OSMetaClass::postModLoad(handle)) {native_battery_stats[0] = -11; return false;}
    return true;
}
#endif

extern "C" void sheng_battery_probe(void) {
#if defined(NX729J_ADSP) && NX729J_ADSP
    // The ADSP thread alone owns the channel. Sampling does not imply
    // permission to publish a new power source. Both are off by default.
    unsigned mode = 0, sample = 0, publish = 0;
    if (!PE_parse_boot_argn("adsp", &mode, sizeof mode) || mode != 2 ||
        !PE_parse_boot_argn("battery", &sample, sizeof sample) || sample != 2 ||
        !PE_parse_boot_argn("nx-batt-ps", &publish, sizeof publish) || publish != 1) return;
    if (nx_register_battery_class())
        __atomic_store_n(&nxPublisherReady, 1u, __ATOMIC_RELEASE);
#else
    unsigned enabled = 0, adsp = 0;
    if (!PE_parse_boot_argn("battery", &enabled, sizeof enabled)) enabled = PE_parse_boot_argn("adsp", &adsp, sizeof adsp) && adsp == 2;
    if (enabled != 1 || native_battery_stats[0]) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_battery_stats[0] = -10; return;}
    native_battery_static_init();
    if (OSMetaClass::postModLoad(handle)) {native_battery_stats[0] = -11; return;}
    sheng_battery_start();
#endif
}
