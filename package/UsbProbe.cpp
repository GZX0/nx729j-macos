// SPDX-License-Identifier: BSD-2-Clause-Patent
// sheng board entry of the QcomDwc3 driver: the controller's classes register here, after the hardware answered, the way a module
// load would register them (see HidInputProbe.cpp for the same deferred metaclass registration).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "NxQmp.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" bool qcom_dwc3_bring_up(bool (*claimResources)(nx_qmp::Grant &));
extern "C" bool qcom_dwc3_claim_resources(nx_qmp::Grant &);
extern "C" void qcom_dwc3_publish(void);
extern "C" void qcom_dwc3_diag(bool);
extern "C" void qcom_dwc3_static_init(void) __asm__("__GLOBAL__sub_I_QcomDwc3.cpp");
extern "C" volatile uint32_t native_usb_stats[54];
extern "C" void qcom_dwc3_host_load(int);
static volatile uint32_t gUsbWorkerStarted;
static void worker(void *, wait_result_t) {
    // UCSI is owned by the battery/ADSP worker and may need several polls
    // after the desktop profile starts.  Do not touch DWC3 until a settled
    // connector grant exists.  This keeps the UFS boot path independent of
    // USB while still allowing a dock or computer that is attached at boot.
    nx_qmp::Grant grant{};
    bool ready = false;
    for (unsigned i = 0; i < 600; ++i) {
        if (qcom_dwc3_claim_resources(grant)) { ready = true; break; }
        IOSleep(500);
    }
    // Once the controller admission succeeds, never retry this boot.
    // bring_up may have mapped rails or PHY state before a later step fails.
    // Retrying after a partial handoff can double-claim those resources.
    bool attempted = false;
    if (ready) {
        attempted = true;
    }
    if (attempted && qcom_dwc3_bring_up(qcom_dwc3_claim_resources)) {
        // AppleUSBXDCI has no personality of its own, so nothing has loaded it: its constructors and metaclasses, and those of
        // IOUSBDeviceFamily below it, run on this load.
        const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBXDCI");
        native_usb_stats[21] = (uint32_t)loaded;
        if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {native_usb_stats[0] = (uint32_t)-9; thread_terminate(current_thread());}
        // The same for host mode: Apple's xHCI driver and the USB host family below it.
        qcom_dwc3_host_load((int)OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBXHCI"));
        void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (!handle) native_usb_stats[0] = (uint32_t)-10;
        else {
            qcom_dwc3_static_init();
            if (OSMetaClass::postModLoad(handle)) native_usb_stats[0] = (uint32_t)-11;
            else {
                qcom_dwc3_publish();
                unsigned mode = 0;
                PE_parse_boot_argn("usb", &mode, sizeof mode);
                if (mode == 2 || mode == 3) qcom_dwc3_diag(mode == 3);
            }
        }
    }
    // A cable-less staged attempt may be retried after the user connects a
    // different dock. Once a grant was admitted, keep this boot's ownership
    // terminal even if a later class or PHY step fails. Re-entering after a
    // partial hardware sequence could double-claim the rails.
    if (!ready) __atomic_store_n(&gUsbWorkerStarted, 0u, __ATOMIC_RELEASE);

    thread_terminate(current_thread());
}
static int startWorker() {
    if (__atomic_exchange_n(&gUsbWorkerStarted, 1u, __ATOMIC_ACQ_REL)) return -16;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&gUsbWorkerStarted, 0u, __ATOMIC_RELEASE);
        return -12;
    }
    thread_deallocate(thread);
    return 0;
}
extern "C" int sheng_usb_start(void) { return startWorker(); }
extern "C" void sheng_usb_probe(void) {
    unsigned enabled = 0;
    // The tested online desktop keeps usb=0 so nx_online::allowed() retains
    // its UFS/Wi-Fi policy.  USB is therefore started only by an explicit
    // desktop sysctl (kern.nxusb_start=1), or by the separate usb=1
    // diagnostic profile.  No MMIO occurs on the normal boot path.
    const bool explicitUsb = PE_parse_boot_argn("usb", &enabled, sizeof enabled) && enabled;
    if (!explicitUsb) return;
    (void)startWorker();
}
