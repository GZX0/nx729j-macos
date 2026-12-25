// SPDX-License-Identifier: BSD-2-Clause-Patent
// One display work loop, with a manual clock and the Adreno global fence prefix.
#include <assert.h>
#include <stdint.h>

constexpr int kIOReturnSuccess = 0;
struct OSObject {};
struct OriginalLegacySwapRequest { uint64_t generation = 1; bool valid = true; };
struct IOTimerEventSource {
    bool armed = false, fail = false;
    int setTimeoutUS(unsigned us) {
        assert(us == 200 && !armed);
        armed = !fail;
        return fail ? -1 : kIOReturnSuccess;
    }
};

struct NativeLegacyDisplay : OSObject {
    OriginalLegacySwapRequest first, second;
    OriginalLegacySwapRequest *head = &first;
    const OriginalLegacySwapRequest *fenceFor = nullptr;
    IOTimerEventSource timer, other;
    IOTimerEventSource *fenceTimer = &timer;
    bool transferred = false, fenceCaptured = false;
    uint32_t fenceTarget = 0;
    uint64_t fenceSince = 0, now = 1000;
    unsigned kicks = 0, copies = 0, waits = 0;
    enum { Unpublished, Busy, Known, Error } state = Known;
    uint32_t submitted = 7, retired = 6;

    const auto *pendingSwapRequest() const { return head; }
    bool isValidated(const OriginalLegacySwapRequest *r) const { return r && r->valid; }
    uint64_t validatedMachAt(const OriginalLegacySwapRequest *r) const { return r->generation; }
    uint64_t nowUs() const { return now; }
    void stat(unsigned index) { assert(index == 6); ++waits; }
    static void IOLog(const char *, ...) {}
    bool native_adreno_fences_detail(uint32_t *sub, uint32_t *done, uint32_t *detail) const {
        detail[2] = state;
        if (state != Known) return false;
        *sub = submitted;
        *done = retired;
        return true;
    }
    void kickSwapQueue() {
        ++kicks;
        if (transferred || !isValidated(head)) return;
        if (nxCpuFence && !nxCpuReady(head)) return;
        ++copies;
    }
    void fire(unsigned elapsed = 200) {
        assert(timer.armed && transferred);
        timer.armed = false;
        now += elapsed;
        nxCpuFired(this, &timer);
    }
    // Extracted by test_nx729j_fence.py. Value-initialize the display to mimic IOKit.
#include "NxCpuFence.inc"
};

using Display = NativeLegacyDisplay;

static void producer() {
    Display d{};
    d.nxCpuFence = true;
    d.state = Display::Unpublished;
    d.kickSwapQueue();
    assert(d.copies == 1 && !d.timer.armed && !d.fenceFor && !d.nxFallbacks);
    d.state = Display::Busy;
    d.kickSwapQueue();
    assert(!d.fenceCaptured && d.nxChecked == 2 && d.nxWaits == 1);
    d.state = Display::Known;
    d.fire();
    assert(d.fenceCaptured && d.fenceTarget == 7);
    d.state = Display::Unpublished;
    d.fire(); // Losing the provider after capture cannot complete this frame.
    d.state = Display::Known;
    d.submitted = 10;
    d.retired = 7;
    d.fire(); // A later submission must not move the captured target.
    assert(d.copies == 2 && !d.transferred && !d.fenceFor && !d.timer.armed);
    assert(d.nxMaxUs == 600 && d.waits == 1 && d.nxWaits == 1 && !d.nxFallbacks);
}

static void fallback() {
    Display d{};
    d.nxCpuFence = true;
    d.state = Display::Error;
    d.kickSwapQueue();
    d.fire(49800);
    assert(d.timer.armed && !d.copies && !d.nxFallbacks);
    d.fire();
    assert(d.copies == 1 && d.nxFallbacks == 1 && d.nxMaxUs == 50000 && !d.timer.armed);
    d.state = Display::Known;
    d.kickSwapQueue();
    d.timer.fail = true;
    d.fire();
    assert(d.copies == 2 && d.nxFallbacks == 2 && !d.fenceFor && !d.transferred);
    d.kickSwapQueue(); // Timer fails on the initial poll too.
    assert(d.copies == 3 && d.nxFallbacks == 3 && !d.timer.armed && d.nxWaits == 2);
}

static void replaceHead(bool reuse) {
    Display d{};
    d.nxCpuFence = true;
    d.kickSwapQueue();
    if (reuse) d.head->generation += uint64_t(1) << 32;
    else d.head = &d.second;
    d.submitted = 8;
    d.retired = 7;
    d.fire(49800);
    assert(d.fenceFor == d.head && d.fenceTarget == 8 && d.nxChecked == 2 && d.nxWaits == 2);
    d.fire(); // Only the old generation would have timed out.
    assert(!d.copies && !d.nxFallbacks);
    d.retired = 8;
    d.fire();
    assert(d.copies == 1 && d.nxMaxUs == 400);
}

static void cancellation() {
    Display d{};
    d.nxCpuFence = true;
    d.kickSwapQueue();
    Display::nxCpuFired(&d, &d.other);
    assert(d.kicks == 1 && d.transferred);
    d.head->valid = false;
    d.fire();
    assert(d.kicks == 2 && !d.copies && !d.fenceFor && !d.transferred);
    d.head = &d.second;
    d.kickSwapQueue();
    d.fenceFor = nullptr; // A cancelled request may have a late timer callback.
    d.fire();
    assert(d.kicks == 3 && !d.copies);
    d.transferred = false;
    d.fenceFor = d.head;
    Display::nxCpuFired(&d, &d.timer);
    assert(d.kicks == 3 && !d.copies);
    d.nxCpuFence = false;
    d.kickSwapQueue();
    assert(d.copies == 1 && !d.timer.armed); // Disabled wait keeps the original copy path.
}

int main() {
    producer();
    fallback();
    replaceHead(false);
    replaceHead(true);
    cancellation();
    Display d{};
    d.nxCpuFence = true;
    d.submitted = 1;
    d.retired = UINT32_MAX;
    d.kickSwapQueue();
    assert(!d.copies);
    d.retired = 1;
    d.fire();
    d.submitted = UINT32_MAX;
    d.retired = 1;
    d.kickSwapQueue();
    assert(d.copies == 2 && d.waits == 1 && !d.nxFallbacks);
}
