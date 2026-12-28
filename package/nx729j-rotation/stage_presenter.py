#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage user-space sources separately. Never change the active checkout or a boot image."""
import argparse
import hashlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
# AdrenoMetal a28c12ee2abee7ad6297c43f54a2629a6c3c33d1 used by core 0531d414.
PINS = {
    "GpuScanoutPresenter.h": "ddbafdb494788350806ead7abafb6a1c7ec2712e1ccb5a4c60f74f6c4d24e3ce",
    "GpuScanoutClient.h": "4a217d50c87809037cde33eeb7943c2cf719bdff5ac8c44dde3dc2621dcd4416",
    "shaders/scanout_convert.ll": "a7d2660ec3b3e0f88db02e1942f9b30f2df710020188d6f03d7b5cb0fb0df446",
}


def change(src, old, new):
    if src.count(old) != 1:
        raise ValueError("unexpected source layout")
    return src.replace(old, new)


def stage(directory):
    inputs = {}
    for name, sha in PINS.items():
        data = (directory / name).read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(data).hexdigest() != sha:
            raise ValueError("wrong AdrenoMetal revision for " + name)
        inputs[name] = data.decode("utf-8")
    # The pinned shader and the two new kernels have identical argument ABI.
    # Reuse the existing metadata nodes without changing the original functions.
    ir = inputs["shaders/scanout_convert.ll"]
    extra = (HERE / "scanout_rotate.ll").read_text(encoding="ascii")
    functions = extra[extra.index("define void @"):extra.index("attributes #0")]
    ir = change(ir, "attributes #0", functions + "attributes #0")
    ir = change(ir, "!air.kernel = !{!9, !22}", "!air.kernel = !{!9, !22, !26, !27}")
    ir += "\n!26 = !{ptr @nx729j_rotate_convert, !10, !11}\n!27 = !{ptr @nx729j_rotate_bgra, !10, !23}\n"
    presenter = inputs["GpuScanoutPresenter.h"]
    presenter = change(presenter, '#include <atomic>', '#include <atomic>\n#include "RotationLayout.h"')
    start = "    Result present(const Frame &frame) {\n        if (!ready()) return kBadScanout;"
    presenter = change(presenter, start, start + """
        if (scanout_.width == 1116 && scanout_.height == 2480 &&
            (frame.width != scanout_.width || frame.height != scanout_.height))
            return nxRotate(frame);""")
    presenter = change(presenter, "private:\n", 'private:\n#include "NativeRotation.inc"\n')
    client = inputs["GpuScanoutClient.h"]
    orig = "        const gpupresent::Result r = presenter_->present("
    client = change(client, orig, """
        // Check the actual mapped length before the transport rounds to pages.
        const bool rotated = scanout_.width == 1116 && scanout_.height == 2480 &&
                             swap.width == 2480 && swap.height == 1116;
        const bool tooShort = rotated && (!swap.stride || swap.height > swap.bytes / swap.stride);
        const gpupresent::Result r = tooShort || swap.bytes > UINT64_MAX - (page - 1) ?
            gpupresent::kBadFrame : presenter_->present(""")
    # The original readback indexes X up to the source width. Check physical
    # columns instead and keep the volatile reads aligned and 32-bit.
    client = change(client, "        for (uint32_t y = 0; y < rows; ++y) {", """
        if (scanout_.width == 1116 && scanout_.height == 2480 &&
            swap.width == 2480 && swap.height == 1116) {
            for (uint32_t y = 0; y < rows; ++y) {
                for (uint32_t x = 0; x < 1116; ++x) {
                    if (shown[(size_t)y * (scanout_.stride / 4) + x] !=
                        surface[(size_t)(1115 - x) * (swap.stride / 4) + y]) {
                        ++stats_->mismatchRows;
                        break;
                    }
                }
            }
            ++stats_->verified;
            return;
        }
        for (uint32_t y = 0; y < rows; ++y) {""")
    return {"GpuScanoutPresenter.h": presenter, "GpuScanoutClient.h": client,
            "shaders/scanout_convert.ll": ir,
            **{f: (HERE / f).read_text(encoding="ascii") for f in ("NativeRotation.inc", "RotationLayout.h")}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("adreno", type=Path)
    parser.add_argument("output", type=Path, help="new scratch directory")
    args = parser.parse_args()
    outputs = stage(args.adreno)
    args.output.mkdir(exist_ok=False)
    for name, text in outputs.items():
        path = args.output / name
        path.parent.mkdir(exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
