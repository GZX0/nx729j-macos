// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual EE0 sampling paths with a synthetic v7 observer.
#include "NxUsbSense.h"
#include "NxUsbObserver.h"
#include <assert.h>
#include <string.h>

namespace {
constexpr int rev = 23, cc = 673, rep = 633;
uint32_t core[0x3000/4], cnfg[0x4000/4], obs[0x6000/4];
const br_arbiter arb{core, cnfg, 0};
struct Byte { int apid; uint8_t reg, value; };
constexpr Byte port[] = {
    {rev,4,0x51}, {rev,5,0x47}, {cc,4,2}, {cc,5,0xae},
    {cc,11,0x29}, {cc,6,2}, {cc,10,0x39}, {cc,11,0x29},
};
constexpr Byte repeater[] = {
    {rep,4,11}, {rep,5,14}, {rep,8,128}, {rep,0x46,128}, {rep,0xe8,0},
    {rep,0xed,0}, {rep,0x51,8}, {rep,0x54,3}, {rep,0x57,5}, {cc,11,0x29},
};
constexpr unsigned total = 36;
Byte byteAt(unsigned i) {
    assert(i < total);
    return i < 16 ? port[i%8] : repeater[(i-16)%10];
}
struct Model {
    unsigned at, calls = 0;
    uint32_t status = 9, again = 0;
    bool detach = false, remap = false, sleep = false, timeout = false;
} m{};

int transaction(volatile uint32_t *observer, const br_arbiter *a, int apid, uint8_t reg,
                uint8_t *value, uint32_t *failure) {
    nx_usb::ObserverGuard other;
    assert(!other.ready() && observer == obs && a == &arb);
    // A second attempt must restart at REVID, even after a repeater error.
    const bool second = m.calls >= m.at;
    const auto i = m.calls++ - (second ? m.at : 0);
    const auto b = byteAt(i);
    assert(b.apid == apid && b.reg == reg);
    if (i + 1 == m.at && (!second || m.again)) {
        if (m.remap) core[BR_APID_MAP/4 + rev] = 0;
        *failure = second ? m.again : m.status;
        return m.timeout ? 1 : 2;
    }
    if (m.detach && second && apid == cc && reg >= 6)
        *value = reg == 10 ? 0xc0 : 0;
    else *value = b.value;
    return 0;
}
} // namespace

#define br_read8_status transaction
#include "NxTypeC.h"
#undef br_read8_status
uint32_t nx_usb::ObserverGuard::state = 0;

int main() {
    using namespace nx_port_live;
    core[0] = 0x70000001;
    core[BR_FEATURES/4] = 768;
    core[BR_APID_MAP/4 + rev] = 0x70100;
    core[BR_APID_MAP/4 + cc] = 0x72b00;
    core[BR_APID_MAP/4 + rep] = 0x7fd00;
    auto ready = [] {return !m.sleep || m.calls < m.at;};
    auto take = [&] {return sampleInteractive(arb, obs, ready);};
    for (unsigned at = 1; at <= total; ++at) {
        const auto b = byteAt(at - 1);
        const bool allowed = (b.apid == cc && b.reg == 11) ||
                             (b.apid == rep && (b.reg == 4 || b.reg == 0x46));
        m = {at};
        const auto host = sampleMapped(arb, obs, ready);
        assert(m.calls == at && host.failedStatus == 9 && host.failedReg == b.reg);
        m = {at};
        const auto result = take();
        if (!allowed) {
            assert(m.calls == at && result.failedStatus == 9 && result.failedApid == b.apid);
            continue;
        }
        assert(m.calls == at + total && result.state == 2 && result.attach == Status::Attached);
        assert(result.failedApid == -1 && !result.failedStatus && !result.failedPpid && !result.failedReg);
        assert(result.repeater.tuned && result.repeater.tune == nx_eusb2::mainline);
        constexpr uint32_t errors[] = {3,5,7,11,13,15,0x80000009};
        for (auto error : errors) {
            m = {at,0,error};
            assert(take().failedStatus == error && m.calls == at);
        }
        m = {at,0,9,9};
        assert(take().failedStatus == 9 && m.calls == 2 * at);
        m = {at,0,9,5};
        assert(take().failedStatus == 5 && m.calls == 2 * at);
        m = {at};
        m.sleep = true;
        assert(take().state == -9 && m.calls == at);
        m = {at};
        m.remap = true;
        assert(take().state == -2 && m.calls == at);
        core[BR_APID_MAP/4 + rev] = 0x70100;
        m = {at};
        m.detach = true;
        const auto detached = take();
        assert(detached.attach == Status::Detached && !detached.repeater.kind && m.calls == at + 16);
        // Identical PMIC data from a new insertion cannot carry the old role.
        m = {at};
        auto replug = [](uint32_t *gen, uint32_t *status) {
            *gen = m.calls ? 43 : 42; *status = 0x402b0000; return true;
        };
        const auto changed = connectedSample(replug, [&] {
            return withDirection([](unsigned off) {return off ? 0u : 1u;}, take);
        }, false);
        assert(changed.state == 2 && changed.directionMatches() && !changed.ucsiValid &&
               !changed.generation && !strcmp(changed.data,"unknown") && m.calls == at + total);
    }
    // A timeout, even with a misleading status, must retire the observer.
    m = {20};
    m.timeout = true;
    const auto retired = take();
    assert(m.calls == 20 && !strcmp(retired.repeater.state,"timeout"));
    assert(take().state == -8 && m.calls == 20);
}
