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
    static constexpr uint32_t group = 0xd00;
    static constexpr uint32_t active = 1u << 16, trigger = 1u << 24;
    static constexpr uint32_t readMessage = (1u << 8) | 8u;
    static_assert(!(readMessage & (1u << 16)), "VRM read must never contain WRITE");

    bool idle() {
        if (!io.owns() || ((io.load(0) >> 16) & 255) != 3 ||
            !(io.load(group) & 1u) || io.load(group + 4)) return false;
        // Do not borrow sleep/wake slots or submit alongside other clients.
        for (unsigned i = 0; i < 3; ++i) {
            const uint32_t base = group + i * 0x2a0;
            if (io.load(base + 0x28) != 1 || io.load(base + 0x2c) || io.load(base + 0x24)) return false;
        }
        return true;
    }
    bool put(uint32_t offset, uint32_t value) {
        return io.owns() && io.store(group + offset, value);
    }
    bool one(uint32_t address, uint32_t &value) {
        if (!idle()) {
            held_ = !io.owns();
            return false;
        }
        held_ = true;
        // RSC v3 uses 8 even for reads. Only >= 4.5 uses length 4.
        // Do not write CMD_DATA and never globally overwrite IRQ_ENABLE.
        if (!put(0x34, readMessage) || !put(0x38, address) || !put(0x2c, 1) ||
            !put(0x24, active) || io.load(group + 4) || !put(0x24, active | trigger) ||
            !io.waitDone(100) || !io.owns() || io.load(group + 4) != 1 ||
            io.load(group + 0x28) != 1 || io.load(group + 0x2c) != 1 ||
            !(io.load(group + 0x40) & (1u << 16)) ||
            io.load(group + 0x34) != readMessage || io.load(group + 0x38) != address) return false;
        const uint32_t data = io.load(group + 0x44);
        // Clear trigger before clearing active mode. Only clear this request.
        if (!put(0x24, active) || !put(0x24, 0) || !put(0x2c, 0) || !put(0x08, 1) ||
            !idle()) return false;
        held_ = false;
        value = data;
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
        if (held_ || !wlanRoutes(db, bytes, bases) || !io.claim()) return false;
        VrmSample first{};
        for (unsigned pass = 0; pass < 2; ++pass) {
            for (unsigned i = 0; i < 2; ++i) {
                uint32_t mv = 0, en = 0, mode = 0;
                if (!one(bases[i], mv) || !one(bases[i] + 4, en) || !one(bases[i] + 8, mode)) {
                    if (!held_) io.release();
                    return false;
                }
                const auto &prev = first.rail[i];
                // Reject reserved bits rather than accepting all-ones MMIO.
                if (mv > 0x1fff || en > 1 || mode > 7 ||
                    (pass && (mv != prev.mv || en != prev.enabled || mode != prev.mode))) {
                    io.release();
                    return false;
                }
                first.rail[i] = {uint16_t(mv), uint8_t(en), uint8_t(mode)};
            }
        }
        io.release();
        out = first;
        return true;
    }
};
} // namespace nx_wcn
