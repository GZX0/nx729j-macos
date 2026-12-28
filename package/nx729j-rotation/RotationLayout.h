// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace nx_rotation {
template<class Image>
inline bool bounded(const Image &im, size_t bpp, size_t page) {
    const auto va = reinterpret_cast<uintptr_t>(im.base);
    if (!va || (va & (page - 1)) || (im.bytes & (page - 1)) || va > UINTPTR_MAX - im.bytes)
        return false;
    return im.stride >= im.width * bpp && im.stride <= 65536 &&
           !(im.stride & (bpp - 1)) && im.height <= im.bytes / im.stride;
}
template<class Frame, class Panel>
inline bool valid(const Frame &src, const Panel &dst, bool half, size_t page) {
    if (src.width != 2480 || src.height != 1116 || dst.width != 1116 || dst.height != 2480 ||
        (page != 4096 && page != 16384) || !bounded(src, half ? 8 : 4, page) || !bounded(dst, 4, page))
        return false;
    const auto a = reinterpret_cast<uintptr_t>(src.base);
    const auto b = reinterpret_cast<uintptr_t>(dst.base);
    return a + src.bytes <= b || b + dst.bytes <= a;
}
} // namespace nx_rotation
