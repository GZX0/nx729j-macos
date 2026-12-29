// SPDX-License-Identifier: BSD-2-Clause-Patent
// Screen Lock grace period metadata only. Success conveys no authentication
// or authorization. The caller must enforce both independently.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace nx_screen {
struct Preference {
    uint32_t seconds;
    bool acm; // Which nonempty OCTET STRING was present, never its contents.
};

constexpr size_t maxBytes = 1024;

namespace detail {
struct Reader {
    const uint8_t *p;
    size_t left;

    // Consume a canonical header and bound the payload by its enclosing TLV.
    bool header(uint8_t tag, size_t &length) {
        if (left < 2 || p[0] != tag) return false;
        const uint8_t first = p[1];
        p += 2;
        left -= 2;
        if (first < 128) {
            length = first;
        } else {
            const size_t width = first & 127u;
            if (!width || width > 2 || width > left || !p[0]) return false;
            length = width == 1 ? p[0] : (size_t(p[0]) << 8) | p[1];
            if (length < 128) return false;
            p += width;
            left -= width;
        }
        return length <= left;
    }
};
} // namespace detail

// Platform configuration dictionaries accept either entry order. Require
// exactly gp and one of p/acmh, with canonical lengths and INTEGER encoding.
// Leave out unchanged on failure. Never read OCTET STRING payload bytes.
inline bool parse(const uint8_t *buf, size_t size, Preference &out) {
    if (!buf || size > maxBytes) return false;
    detail::Reader dict{buf,size};
    size_t n;
    if (!dict.header(0x31,n) || n != dict.left) return false;
    Preference result{};
    bool period = false, context = false;
    for (unsigned i = 0; i < 2; ++i) {
        if (!dict.header(0x30,n)) return false;
        detail::Reader entry{dict.p,n};
        dict.p += n;
        dict.left -= n;
        if (!entry.header(0x0c,n)) return false;
        const uint8_t *key = entry.p;
        entry.p += n;
        entry.left -= n;
        if (n == 2 && key[0] == 'g' && key[1] == 'p') {
            if (period || !entry.header(0x02,n) || !n || n > 4 || n != entry.left) return false;
            if ((entry.p[0] & 0x80u) || (n > 1 && !entry.p[0] && !(entry.p[1] & 0x80u)))
                return false;
            for (size_t j = 0; j < n; ++j) result.seconds = (result.seconds << 8) | entry.p[j];
            period = true;
        } else {
            const bool acm = n == 4 && key[0] == 'a' && key[1] == 'c' && key[2] == 'm' && key[3] == 'h';
            if (context || (!acm && !(n == 1 && key[0] == 'p'))) return false;
            if (!entry.header(0x04,n) || !n || n != entry.left) return false;
            result.acm = acm;
            context = true;
        }
    }
    if (dict.left || !period || !context) return false;
    out = result;
    return true;
}
} // namespace nx_screen
