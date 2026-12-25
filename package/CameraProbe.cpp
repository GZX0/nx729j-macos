/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * CameraProbe.cpp - Board entry point for SM8550 dual cameras (drivers/QcomCamera).
 *
 * The sheng camera power sequence and sensors are unverified on NX729J.
 * Never start the delayed worker implicitly, even with USB or display off.
 * Only an explicit cam=1 requests hardware probing and, on macOS, virtual UVC.
 */
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "QcomCameraDarwin.h"

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern "C" void sheng_uvc_start(void) __attribute__((weak_import));

static void cameraWorker(void *, wait_result_t)
{
    /* Wait for QcomDwc3 / IOUSBHostFamily initial load to settle before attaching virtual UVC. */
    IOSleep(4500);
    if (qcom_camera_probe() == 0 && &sheng_uvc_start) {
        sheng_uvc_start();
    }
    thread_terminate(current_thread());
}
#endif

extern "C" void sheng_camera_probe(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("cam", &enabled, sizeof(enabled)) || enabled != 1) return;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    thread_t thread = nullptr;
    if (kernel_thread_start(cameraWorker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    }
#else
    (void)qcom_camera_probe();
#endif
}
