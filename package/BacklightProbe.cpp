// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starts the panel brightness service (AppleARMBacklight.cpp) with boot argument backlight=1: registers that file's classes with the
// kernel's module (its static initializer, which the build takes out of __mod_init_func), then lets it set up the engines and publish.
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_backlight_static_init(void) __asm__("__GLOBAL__sub_I_AppleARMBacklight.cpp");
extern "C" void sheng_backlight_start(void);
#ifdef NX729J_PANEL
extern "C" bool nx_panel_slider_selected();
extern "C" void nx_backlight_start();
#endif
// See AppleARMBacklight.cpp for the meaning of each entry.
extern "C" {volatile int32_t native_backlight_stats[16];}

extern "C" void sheng_backlight_probe(void) {
#ifdef NX729J_PANEL
    // Never bring up the tablet's KTZ8866 buses on NX729J.
    if (!nx_panel_slider_selected() || native_backlight_stats[0]) return;
#else
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("backlight", &enabled, sizeof enabled) || enabled != 1 || native_backlight_stats[0]) return;
#endif
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_backlight_stats[9] = -12; native_backlight_stats[0] = -5; return;}
    native_backlight_static_init();
    const OSReturn status = OSMetaClass::postModLoad(handle);
    if (status) {native_backlight_stats[9] = status; native_backlight_stats[0] = -5; return;}
#ifdef NX729J_PANEL
    nx_backlight_start();
#else
    sheng_backlight_start();
#endif
}
