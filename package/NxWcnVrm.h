// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DRV2 active-only RPMh reads, based on Linux a79543c10b20
// drivers/soc/qcom/rpmh{,-rsc}.c and drivers/regulator/qcom-rpmh-regulator.c.
// No MMIO backend selected here. A stable response is a resource setting,
// not proof of an exclusive AP vote or permission to change a supply.
#pragma once
#include "NxWcnRails.h"

namespace nx_wcn {
struct VrmSetting {
    uint16_t mv;
    uint8_t enabled, mode;
};
struct VrmSample {
    VrmSetting rail[2];  // smpg5 and smpg2
};
struct VrmExtendedSample {
    VrmSetting rail[5];  // smpg5, smpg2, smpg6, smpg4, ldoe1
};

// Extend only the reader's address list. Shared supplies must never be
// added to wlanRoutes(), which is also the allowlist for power requests.
inline bool extendedReadRoutes(const uint8_t *db, size_t bytes, uint32_t (&bases)[5]) {
    uint32_t dedicated[2];
    if (!wlanRoutes(db, bytes, dedicated)) return false;
    bases[0] = dedicated[0];
    bases[1] = dedicated[1];
    constexpr unsigned shared[] = {5, 4, 6};
    for (unsigned n = 0; n < 3; ++n) {
        QcomRpmhResource r{};
        if (qcom_cmd_db_find(db, bytes, resources[shared[n]], &r) || (r.address >> 16) != Vrm) return false;
        bases[n + 2] = r.address;
    }
    // wlanRoutes already validated all slave table bounds, named entries
    // and alignment. Reject unknown aliases of any field, including headroom.
    unsigned seen = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const uint8_t *s = db + 8 + 16 * i;
        if (!word(s)) break;
        const uint8_t *entry = db + 144 + word(s + 2);
        for (unsigned j = 0; j < word(s + 6); ++j, entry += 24) {
            const uint32_t addr = word(entry + 16) | uint32_t(word(entry + 18)) << 16;
            for (unsigned n = 2; n < 5; ++n) {
                if ((addr & 0xffff0u) != bases[n]) continue;
                const size_t at = 144u + word(s + 4) + word(entry + 22), len = word(entry + 20);
                if ((seen & (1u << n)) || addr != bases[n] || word(s) != Vrm ||
                    len < 4 || at > bytes || len > bytes - at || (db[at] & 15) != 1) return false;
                seen |= 1u << n;
            }
        }
    }
    return seen == 0x1c;
}

// One sleepable owner. claim() must serialize the active group, verify
// the A17 DRV2 mapping (at least 0x2000), install the TCS0 interrupt route
// and exclude ADSP, GPU, USB and other users. load/store operate at offsets
// from DRV2, not the TCS block. store must synchronize with hardware.
// IRQ_CLEAR at 0xd08 is write-one-to-clear. Verify via IRQ_STATUS at
// 0xd04, not by reading back IRQ_CLEAR. Never clear foreign interrupts.
// waitDone must observe a fresh completion, leaving the IRQ latch for us.
// After a partial transfer, leave the controller with its owner. Do not
// acknowledge an unknown IRQ, reissue the command, or synthesize a result.
template<class Backend>
class VrmReader {
    Backend &io;
    bool held_ = false;
    uint32_t irqMask_ = 0;
    static constexpr uint32_t group = 0xd00;
    static constexpr uint32_t active = 1u << 16, trigger = 1u << 24;
    static constexpr uint32_t readMessage = (1u << 8) | 8u;
    static_assert(!(readMessage & (1u << 16)), "VRM read must never contain WRITE");

    // This reader never writes WAIT_FOR_CMPL. Refuse inherited wait masks,
    // foreign activity or a changed IRQ route at every transaction boundary.
    bool ready(uint32_t control, uint32_t enabled, uint32_t pending) {
        if (!io.owns() || ((io.load(0) >> 16) & 255) != 3 ||
            !(irqMask_ & 1u) || (irqMask_ & ~7u) || io.load(group) != irqMask_) return false;
        // Do not borrow sleep/wake slots or submit alongside other clients.
        for (unsigned i = 0; i < 3; ++i) {
            const uint32_t base = group + i * 0x2a0;
            if (io.load(base + 0x20) || io.load(base + 0x28) != 1 ||
                io.load(base + 0x2c) != (i ? 0 : enabled) ||
                io.load(base + 0x24) != (i ? 0 : control)) return false;
        }
        return io.load(group + 4) == pending && io.owns();
    }
    bool put(uint32_t offset, uint32_t value) {
        return io.owns() && io.store(group + offset, value);
    }
    bool one(uint32_t address, uint32_t &value) {
        if (!ready(0, 0, 0)) {
            held_ = !io.owns();
            return false;
        }
        held_ = true;
        // RSC v3 uses 8 even for reads. Only >= 4.5 uses length 4.
        // Do not write CMD_DATA and never globally overwrite IRQ_ENABLE.
        if (!put(0x34, readMessage) || !put(0x38, address) || !put(0x2c, 1) ||
            !put(0x24, active) || !ready(active, 1, 0) ||
            io.load(group + 0x34) != readMessage || io.load(group + 0x38) != address ||
            !put(0x24, active | trigger) || !io.owns() || !io.waitDone(100) ||
            !ready(active | trigger, 1, 1)) return false;
        // Require COMPL, with at most ISSUED alongside it. A stale completion
        // alone or an all-ones CMD_STATUS cannot authorize the response.
        if ((io.load(group + 0x40) & ~(1u << 8)) != (1u << 16) ||
            io.load(group + 0x34) != readMessage || io.load(group + 0x38) != address) return false;
        const uint32_t data = io.load(group + 0x44);
        // Clear trigger before clearing active mode. Only clear this request.
        if (!ready(active | trigger, 1, 1) || !put(0x24, active) || !put(0x24, 0) ||
            !put(0x2c, 0) || !ready(0, 0, 1) || !put(0x08, 1) || !ready(0, 0, 0)) return false;
        held_ = false;
        value = data;
        return true;
    }
    template<size_t N>
    bool collect(const uint32_t (&bases)[N], VrmSetting (&out)[N]) {
        if (!io.claim()) return false;
        if (!io.owns()) {
            held_ = true;
            return false;
        }
        irqMask_ = io.load(group);
        constexpr uint32_t limits[] = {0x1fff, 1, 7};
        uint32_t first[N][3]{};
        for (unsigned pass = 0; pass < 2; ++pass) {
            for (unsigned i = 0; i < N; ++i) {
                for (unsigned field = 0; field < 3; ++field) {
                    uint32_t v = 0;
                    if (!one(bases[i] + 4 * field, v) || v > limits[field] ||
                        (pass && v != first[i][field])) {
                        if (!held_) io.release();
                        return false;
                    }
                    first[i][field] = v;
                }
            }
        }
        io.release();
        for (unsigned i = 0; i < N; ++i)
            out[i] = {uint16_t(first[i][0]), uint8_t(first[i][1]), uint8_t(first[i][2])};
        return true;
    }
public:
    explicit VrmReader(Backend &backend) : io(backend) {}
    VrmReader(const VrmReader &) = delete;
    VrmReader &operator=(const VrmReader &) = delete;
    bool held() const { return held_; }
    bool sample(const uint8_t *db, size_t bytes, VrmSample &out) {
        out = {};
        uint32_t bases[2];
        return !held_ && wlanRoutes(db, bytes, bases) && collect(bases, out.rail);
    }
    bool sampleExtended(const uint8_t *db, size_t bytes, VrmExtendedSample &out) {
        out = {};
        uint32_t bases[5];
        return !held_ && extendedReadRoutes(db, bytes, bases) && collect(bases, out.rail);
    }
};
} // namespace nx_wcn
