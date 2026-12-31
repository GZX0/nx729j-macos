// SPDX-License-Identifier: BSD-2-Clause-Patent
// Like HidInputProbe, register the IOHIDDevice subclass only after its family
// is running. Keep this outside the translation unit that owns the constructor.
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include "NxTouchMouse.h"
#ifdef KERNEL
#include "NxUsbHid.h"
#endif

extern kmod_info_t g_kernel_kmod_info;
extern "C" void nx_touch_mouse_static_init(void) __asm__("__GLOBAL__sub_I_NxTouchMouse.cpp");
extern "C" int nx_touch_mouse_attach(IOService *);

extern "C" int nx_touch_mouse_start(IOService *resource) {
    unsigned enable = 0;
    if (!resource || !PE_parse_boot_argn("nx-touch", &enable, sizeof enable) ||
        (enable != 1 && enable != 2))
        return kIOReturnNotReady;
    // A failed registration cannot safely run the metaclass constructor again.
    static unsigned attempted;
    if (__atomic_exchange_n(&attempted, 1u, __ATOMIC_ACQ_REL)) return kIOReturnNotReady;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return kIOReturnNoMemory;
    nx_touch_mouse_static_init();
    if (OSMetaClass::postModLoad(handle)) return kIOReturnNotReady;
#ifdef KERNEL
    // Retain the shared IOHIDResource once. No bus access or USB device
    // creation on this thread, even if USB is physically connected.
    nx_usb_hid_ready(resource);
#endif
    if (enable == 1) return nx_touch_mouse_attach(resource);
    const int status = nx_screen_attach(resource);
    unsigned keys = 0;
    if (!status && PE_parse_boot_argn("buttons", &keys, sizeof keys) && keys == 2) {
        // Optional side keys cannot prevent the working touchscreen from starting.
        if (!nx_keys_attach(resource)) nx_buttons_begin();
    }
    return status;
}
