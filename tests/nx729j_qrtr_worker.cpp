// SPDX-License-Identifier: BSD-2-Clause-Patent
// Worker-side queue lock and reset at a GLINK generation boundary.
#include <assert.h>
#include <string.h>
struct QcomGlinkChannel {};
struct IOLock { bool held; } storage{};
IOLock *gClientLock;
void IOLockLock(IOLock *lock) { assert(lock && !lock->held); lock->held=true; }
void IOLockUnlock(IOLock *lock) { assert(lock && lock->held); lock->held=false; }
struct ShengAdspChannel {
    const char *name;
    struct { void (*state)(void *,int); } client;
    void *context;
    unsigned head, count;
} gClients[2]{};
unsigned gClientCount;
#if NX729J_ADSP
struct { bool allowClients() const { return true; } } nxWatchdog;
#endif
#include "Worker.inc"
unsigned calls=0;
void change(void *ctx,int up) {
    auto &c=*static_cast<ShengAdspChannel *>(ctx);
    assert(!storage.held);
    const bool purge=NX729J_ADSP && !up && !strcmp(c.name,"IPCRTR");
    assert(c.count==(purge?0u:3u) && c.head==(purge?0u:5u));
    ++calls;
}
int main() {
    assert(!registeredClients() && !pendingClients());
    gClientLock=&storage;
    gClients[0]={"IPCRTR",{change},gClients,5,3};
    gClients[1]={"adsp_apps",{change},gClients+1,5,3};
    assert(!pendingClients());
    __atomic_store_n(&gClientCount,2u,__ATOMIC_RELEASE);
    assert(registeredClients()==2 && pendingClients() && !storage.held);
    clientState(gClients,nullptr,1);
    clientState(gClients,nullptr,0);
    clientState(gClients+1,nullptr,0);
    assert(pendingClients() && !storage.held && calls==3);
    gClients[1].count=0;
    assert(pendingClients()==!NX729J_ADSP && !storage.held);
}
