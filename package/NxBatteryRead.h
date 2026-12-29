// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J PMIC GLINK integer GET messages only. No transport or device I/O.
// Sources: Linux v6.18.66 include/linux/soc/qcom/pmic_glink.h and
// drivers/power/supply/qcom_battmgr.c (qcom_battmgr_request_property,
// qcom_battmgr_sm8350_callback, also used for SM8550). KFCheems/
// nx729j-mainline-linux@fcd37871e01c5fca37d1fb2859a54469647ed132
// kernel/dts/sm8550-nubia-nx729j.dts and patch 0003 retain this GET ABI.
// STATUS follows the enum in include/linux/power_supply.h.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace nx_battery {
enum class Query : uint32_t {
    Capacity, UsbOnline, Status, Voltage, Current, Temperature,
    UsbVoltage = 0x3201, UsbCurrent = 0x3203
};
constexpr size_t bytes = 24;
constexpr uint32_t owner = 32778, requestResponse = 1;

namespace detail {
struct Property { uint32_t opcode, id; };
inline bool lookup(Query query, Property &p) {
    switch (query) {
        case Query::Capacity: p = {0x30, 4}; return true;
        case Query::UsbOnline: p = {0x32, 0}; return true;
        case Query::Status: p = {0x30, 0}; return true;
        case Query::Voltage: p = {0x30, 7}; return true;
        case Query::Current: p = {0x30, 9}; return true;
        case Query::Temperature: p = {0x30, 12}; return true;
        case Query::UsbVoltage: p = {0x32, 1}; return true;
        case Query::UsbCurrent: p = {0x32, 3}; return true;
        default: return false;
    }
}
inline uint32_t le32(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
}  // namespace detail

// Use the exact PMIC GLINK message length without transport padding.
// Neither function modifies its output when validation fails.
inline bool request(Query query, uint8_t *out, size_t length) {
    detail::Property p;
    if (!out || length != bytes || !detail::lookup(query, p)) return false;
    const uint32_t words[] = {owner, requestResponse, p.opcode, 0, p.id, 0};
    static_assert(sizeof words == bytes, "unexpected battery request size");
    for (uint32_t word : words)
        for (unsigned shift = 0; shift < 32; shift += 8) *out++ = uint8_t(word >> shift);
    return true;
}

// Match the pending GET. Capacity is in hundredths of a percent on the
// wire. NX729J A17 qti_battery_charger.ko battery_psy_get_prop rounds
// to nearest percent. Keep the charge state independent of rounding.
// USB presence alone does not establish that the battery is charging.
inline bool reply(Query pending, const uint8_t *data, size_t length, uint32_t *value) {
    detail::Property p;
    if (!data || !value || length != bytes || !detail::lookup(pending, p)) return false;
    if (detail::le32(data) != owner || detail::le32(data + 4) != requestResponse ||
        detail::le32(data + 8) != p.opcode || detail::le32(data + 12) != p.id ||
        detail::le32(data + 20) != 0) return false;
    const uint32_t raw = detail::le32(data + 16);
    switch (pending) {
        case Query::Capacity:
            if (raw > 10000) return false;
            *value = (raw + 50) / 100;
            break;
        case Query::UsbOnline:
            if (raw >= INT32_MAX) return false;
            *value = uint32_t(raw != 0);
            break;
        case Query::UsbVoltage:
            if (raw >= INT32_MAX) return false; // zero is valid on an empty port
            *value = raw;
            break;
        case Query::UsbCurrent:
            if (raw == uint32_t(INT32_MIN) || raw == INT32_MAX) return false;
            *value = raw; // signed input microamps, not battery current
            break;
        case Query::Status:
            if (raw > 4) return false;
            *value = raw;
            break;
        case Query::Voltage:
            if (!raw || raw >= INT32_MAX) return false;
            *value = raw; // microvolts
            break;
        case Query::Current:
            if (raw == uint32_t(INT32_MIN) || raw == INT32_MAX) return false;
            *value = raw; // signed microamps, retain the firmware's polarity
            break;
        case Query::Temperature: {
            // Signed hundredths of a degree to tenths, nearest as in
            // qcom_battmgr. Exclude the unavailable sentinel and widen
            // before rounding to avoid overflowing a signed word.
            if (raw == uint32_t(INT32_MIN) || raw == INT32_MAX) return false;
            const int64_t t = int32_t(raw);
            *value = uint32_t((t + (t < 0 ? -5 : 5)) / 10);
            break;
        }
    }
    return true;
}
}  // namespace nx_battery
