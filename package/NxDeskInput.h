// SPDX-License-Identifier: BSD-2-Clause-Patent
// The board owns a single kernel thread. A running HS HID session may
// lend a synchronous poll callback to the DP scan loop for this call
// only. No independent worker, second xHC, DMA map or ownership grant.
#pragma once
#include <stdint.h>
namespace nx_dock {
struct Pulse {
    void *context=nullptr;
    int (*step)(void *)=nullptr;
    unsigned polls=0;
    int result=1;
    bool inside=false,closing=false;
    int tick() {
        if (closing || inside || !context || !step) return result=-1;
        if (result!=1) return result;
        inside=true;
        const int rc=step(context);
        inside=false;
        if (result!=1 || (rc!=1 && rc!=2)) return result=-1;
        ++polls;
        return result=rc;
    }
};
struct Service {
    // Keep the HID state out of the kernel stack while AUX, training,
    // scanout and HID poll call frames coexist. No user data is exported.
    alignas(16) uint8_t storage[3072]{};
    void *owner=nullptr;
    bool (*display)(void *,Pulse &)=nullptr;
    bool engaged=false,finished=false;
    bool available() const {return owner && display && !engaged && !finished;}
    template<class Poll>
    bool enter(Poll &poll) {
        if (!available()) return false;
        engaged=true;
        Pulse pulse{&poll,[](void *p) {return (*static_cast<Poll *>(p))();}};
        const bool ok=display(owner,pulse);
        finished=true;
        return ok && pulse.polls && pulse.result==2 && !pulse.inside && pulse.closing;
    }
};
} // namespace nx_dock
