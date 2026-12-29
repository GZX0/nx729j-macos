// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include "../package/NxAdspWatchdog.h"

using nx_adsp::Pdc6;
using nx_adsp::Watchdog;
constexpr auto rising = Pdc6::decode(0x30200, 14);
constexpr unsigned flags = 0xa007;
static_assert(Pdc6::pin == 6 && Pdc6::spi == 486 && Pdc6::intid == 518);
static_assert(Pdc6::versionOffset == 0x1000 && Pdc6::configOffset == 0x128 && Pdc6::bankOffset == 0x10);
static_assert(rising.matches(518, flags));

static void snapshots() {
    const uint32_t invalid[] = {0, UINT32_MAX};
    for (auto version : invalid) {
        auto p = Pdc6::decode(version, 14, 64);
        assert(p.trigger == -1 && p.enabled == -1);
    }
    assert(Pdc6::decode(0x30200, UINT32_MAX).enabled == -1);
    assert(Pdc6::decode(0x301ff, 14).enabled == -1);
    assert(Pdc6::decode(0x301ff, 14, UINT32_MAX).enabled == -1);
    for (unsigned type = 0; type < 8; ++type) {
        for (unsigned en = 0; en < 2; ++en) {
            // Deliberately disagree on the legacy and per-pin enables.
            const auto old = Pdc6::decode(0x301ff, type | ((1u - en) << 3), 2 | (en << 6));
            const auto current = Pdc6::decode(0x30200, 0x200 | type | (en << 3), (1u - en) << 6);
            assert(current.enabled == int(en) && current.enabled == old.enabled);
            assert(current.trigger == old.trigger);
            assert(current.trigger == (type == 1 || type == 3 || type == 5 ? -1 : int(type)));
            assert(current.matches(518, flags) == (type == 6 && en));
        }
    }
    assert(!rising.matches(486, flags)); // SPI is not the INTID
    for (unsigned n = 0; n < 7; ++n) assert(!rising.matches(518, 0xa000 | n));
    assert(!rising.matches(518, UINT32_MAX));
    assert(!rising.matches(518, 0xa00f));
}

static void rejected() {
    for (unsigned i = 0; i < 4; ++i) {
        Watchdog w;
        assert(!w.beginStart() && !w.started() && !w.ready());
        assert(!w.confirm(i == 0 ? Pdc6{} : rising, i == 1 ? -1 : 0, i == 2 ? 513 : 518, i == 3 ? 3 : flags));
        assert(w.state() == Watchdog::Rejected && !w.edge());
        assert(!w.confirm(rising, 0, 518, flags) && !w.beginStart());
        assert(!w.allowHandover() && !w.allowClients());
    }
}

static void advance(Watchdog &w, unsigned phase) {
    if (phase >= 1) assert(w.confirm(rising, 0, 518, flags));
    if (phase >= 2) assert(w.beginStart());
    if (phase >= 3) assert(w.started());
    if (phase >= 4) assert(w.ready());
    assert(w.allowHandover() == (phase >= 3) && w.allowClients() == (phase == 4));
}

int main() {
    snapshots();
    rejected();
    // Inject the interrupt at each boundary, including inside attach
    // and inside PAS. The first event is retained across rollback.
    for (unsigned phase = 0; phase <= 4; ++phase) {
        Watchdog w;
        advance(w, phase);
        assert(w.edge() && !w.edge());
        const auto cause = phase < 2 ? Watchdog::EarlyEdge : Watchdog::Fault;
        assert(w.state() == cause && !w.allowHandover() && !w.allowClients());
        assert(!w.confirm(rising, 0, 518, flags) && !w.beginStart() && !w.started() && !w.ready());
        w.beginCleanup();
        assert(!w.edge());
        w.retire();
        assert(w.state() == cause);

        Watchdog stopping;
        advance(stopping, phase);
        stopping.beginCleanup();
        assert(!stopping.allowHandover() && !stopping.allowClients());
        assert(!stopping.edge() && stopping.state() == Watchdog::CleanupEdge);
        stopping.retire();
        assert(!stopping.edge() && stopping.state() == Watchdog::CleanupEdge);
    }
    Watchdog closed;
    advance(closed, 4);
    closed.beginCleanup();
    closed.retire();
    assert(!closed.edge() && closed.state() == Watchdog::Retired);
    assert(!closed.confirm(rising, 0, 518, flags));
}
