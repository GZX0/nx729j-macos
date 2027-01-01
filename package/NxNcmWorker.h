// SPDX-License-Identifier: BSD-2-Clause-Patent
// The board holds a fresh, exclusive PC lease. Latch the unlocked
// console revision before DWC3 starts. End on any change, even if the
// same person locks and unlocks between polls. No automatic retry.
#pragma once
#include "NxAcmPeripheral.h"
#include "NxNcmKernel.h"
#include "NxUsbNode.h"
namespace nx_usb::pc {
template<class IO> struct NetworkWorker final {
    Peripheral<IO,ncm::Channel> device{};
    ncm::Wake wake{};
    static void *operator new(size_t,void *where) noexcept {return where;}
    bool run(const Backend &ops,Activity &out) {
        out={};
        out.network=true;
        out.error=Node;
        if (!ops.network || !ops.valid() || !ncm::nx_ncm_available()) return false;
        auto user=consoleUser(501);
        auto &ch=device.pipe();
        if (!user.current() || !wake.prepare(ch) || !user.current()) {
            user.release();return false;
        }
        const bool started=device.start(ops);
        bool launched=false;
        unsigned failure=0;
        if (started) for (;;) {
            if (!user.current()) {failure=11;break;}
            if (!device.poll()) break;
            if (!user.current()) {failure=11;break;}
            if (!launched && ch.lineOpen()) {
                if (!ncm::nx_ncm_attach(&ch,&wake)) {failure=12;break;}
                launched=true;
            }
            // Never wait for IONetworkingFamily to start or stop.
            wake.pause(wake.stamp(),1);
        }
        ch.shutdown(failure);
        if (device.phase()==Phase::Retained || device.phase()==Phase::Online) device.halt();
        user.release();
        out=device.activity();
        out.network=true;
        if (failure && out.error==None) out.error=Node;
        return started && out.stage==Restored && out.halted;
    }
};
} // namespace nx_usb::pc
