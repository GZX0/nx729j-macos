// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J macOS only. The system administrator can change a display policy
// using the platform configuration tool. This is not a credential verifier.
#if defined(KERNEL)
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#if defined(IOKIT_ENABLE_SHARED_PTR)
#include <libkern/c++/OSSharedPtr.h>
#endif
#include <sys/codesign.h>
#include <sys/proc.h>
#endif
#include "NxScreenPolicy.h"
#include "NxScreenStore.h"

namespace nx_screen {
// Independent sleepable lock. Parallel status requests must not see a
// made-up zero simply because the first reader is in the filesystem.
static IOLock *volatile settingsLock = nullptr;
static IOLock *getLock() {
    auto *lock = __atomic_load_n(&settingsLock, __ATOMIC_ACQUIRE);
    if (lock) return lock;
    auto *fresh = IOLockAlloc();
    if (!fresh) return nullptr;
    if (__atomic_compare_exchange_n(&settingsLock, &lock, fresh, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return fresh;
    IOLockFree(fresh);
    return lock;
}
static bool unverifiedWrite;
struct Guard {
    IOLock *const lock = getLock();
    Guard() { if (lock) IOLockLock(lock); }
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
    ~Guard() { if (lock) IOLockUnlock(lock); }
};
static bool available() {
    unsigned board = 0;
    return native_keyevents_stage == 3 && native_aks_state_enabled() &&
           PE_parse_boot_argn("nx-panel", &board, sizeof board) && board == 4 &&
           keybag_data_ready();
}
struct Administrator {
    bool authorized() const {
        // Use the actual effective administrator privilege. Do not treat
        // a claimed password or an opaque ACM blob as proof of consent.
        auto task = current_task();
        auto proc = current_proc_EXTERNAL();
        if (!task || !proc || !available() ||
            IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) != kIOReturnSuccess ||
            !(proc_selfcsflags() & CS_VALID) || !csproc_get_platform_binary(proc)) return false;
        const char *identifier = csproc_get_identity(proc);
        if (!identifier || strcmp(identifier, "com.apple.sysadminctl") != 0) return false;
        // OSPtr is a return-only alias in XNU. Store the result with the
        // concrete ownership type selected for this translation unit.
        constexpr const char *key = "com.apple.private.admin.writeconfig";
#if defined(IOKIT_ENABLE_SHARED_PTR)
        OSSharedPtr<OSObject> permission = IOUserClient::copyClientEntitlement(task, key);
        return permission.get() == kOSBooleanTrue;
#else
        OSObject *permission = IOUserClient::copyClientEntitlement(task, key);
        const bool accepted = permission == kOSBooleanTrue;
        OSSafeReleaseNULL(permission);
        return accepted;
#endif
    }
    bool copy(uint64_t address, uint8_t *out, size_t size) const {
        return native_aks_keybag_copyin(address, out, size) == 0;
    }
    bool persist(uint32_t seconds) const {
        Guard guard;
        if (!guard.lock || !available()) return false;
        // Close or fsync can fail after data reached the device. Until a
        // verified write, fall back to immediate on subsequent reads.
        unverifiedWrite = !storeSeconds(native_owner_data_device, seconds);
        return !unverifiedWrite;
    }
};
} // namespace nx_screen

extern "C" uint32_t nx_screen_seconds(void) {
    nx_screen::Guard guard;
    uint32_t seconds = 0;
    if (!guard.lock || nx_screen::unverifiedWrite || !nx_screen::available() ||
        !nx_screen::loadSeconds(native_owner_data_device, seconds)) return 0;
    return seconds;
}

// Only loginwindow's normal display timeout can use the previously
// authorized whole-device grace period. Immediate/manual requests,
// non-device handles and unavailable settings all keep the normal lock.
extern "C" bool nx_screen_idle_delay(uint32_t selector, uint64_t handle) {
    if (selector != 8 || (handle != uint64_t(-3) && handle != uint64_t(uint32_t(-3)))) return false;
    auto proc = current_proc_EXTERNAL();
    if (!proc || !(proc_selfcsflags() & CS_VALID) || !csproc_get_platform_binary(proc)) return false;
    const char *name = csproc_get_identity(proc);
    return name && strcmp(name, "com.apple.loginwindow") == 0 && nx_screen_seconds() == nx_screen::never;
}

extern "C" IOReturn nx_screen_configure(const uint64_t *inputs, uint32_t n, uint32_t outputs) {
    nx_screen::Administrator ops;
    switch (nx_screen::set(ops, inputs, n, outputs)) {
        case nx_screen::Result::Saved: return kIOReturnSuccess;
        case nx_screen::Result::Denied: return kIOReturnNotPermitted;
        case nx_screen::Result::Unsupported: return kIOReturnUnsupported;
        case nx_screen::Result::Invalid: return kIOReturnBadArgument;
        default: return kIOReturnError;
    }
}
