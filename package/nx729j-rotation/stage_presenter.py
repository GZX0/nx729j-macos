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
    # Keep the upstream 32-bit table for non-rotated frames. Rotation uses a
    # separate uchar table and entry point so a stale library cannot mix ABIs.
    ir = inputs["shaders/scanout_convert.ll"]
    extra = (HERE / "scanout_rotate.ll").read_text(encoding="ascii")
    functions = extra[extra.index("define void @"):extra.index("attributes #0")]
    ir = change(ir, "attributes #0", functions + "attributes #0")
    ir = change(ir, "!air.kernel = !{!9, !22}", "!air.kernel = !{!9, !22, !26, !27}")
    table = next(line for line in extra.splitlines() if line.startswith("!14 = "))
    if '!"uchar"' not in table or table.count('size", i32 1,') != 2:
        raise ValueError("expected one-byte LUT metadata")
    ir += "\n!26 = !{ptr @nx729j_rotate_u8, !10, !28}\n!27 = !{ptr @nx729j_rotate_bgra, !10, !23}\n"
    ir += "!28 = !{!12, !13, !29, !15, !16}\n" + change(table, "!14 = ", "!29 = ") + "\n"
    presenter = inputs["GpuScanoutPresenter.h"]
    presenter = change(presenter, '#include <atomic>', '#include <atomic>\n#include "RotationLayout.h"')
    setup = "    bool ready() const { return target_ != nil; }"
    presenter = change(presenter, setup, setup + "\n    void prepareRotation() { nxPrepare(); }")
    start = "    Result present(const Frame &frame) {\n        if (!ready()) return kBadScanout;"
    presenter = change(presenter, start, start + """
        if (scanout_.width == 1116 && scanout_.height == 2480 &&
            (frame.width != scanout_.width || frame.height != scanout_.height))
            return nxRotate(frame);""")
    presenter = change(presenter, "private:\n", 'private:\n#include "NativeRotation.inc"\n')
    client = inputs["GpuScanoutClient.h"]
    # The source and target buffers are imports over memory owned by the
    # transport. Release the ARC references before returning those mappings.
    # A second open cannot silently replace a live transport or leak a queue.
    client = change(client, "class Client {\npublic:", """class Client {
public:
    Client() = default;
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;
    ~Client() { delete presenter_; }""")
    client = change(client, "        transport_ = transport;", """        if (presenter_ || !device || !stats ||
            !transport.call || !transport.mapScanout) return false;
        transport_ = transport;""")
    client = change(client, "if (!presenter_->ready()) return fail(3, 0);", """if (!presenter_ || !presenter_->ready()) {
            delete presenter_;
            presenter_ = nullptr;
            return fail(3, 0);
        }""")
    client = change(client, "        NGPWait wait = {timeoutMs};", """        if (!presenter_) return false;
        NGPWait wait = {timeoutMs};""")
    client = change(client, "        stats_->step = 4;",
                    "        presenter_->prepareRotation();\n        stats_->step = 4;")
    client = change(client, "mode.stride < mode.width * 4 || mode.bytes < mode.stride * mode.height",
                    """mode.width > UINT32_MAX || mode.height > UINT32_MAX ||
            mode.stride < mode.width * 4 || mode.height > mode.bytes / mode.stride""")
    client = change(client, "if (status || !address || length < mode.bytes)", """if (status || !address ||
            (page != 4096 && page != 16384) || mode.bytes > UINT64_MAX - (page - 1) ||
            (address & (page - 1)) || length < ((mode.bytes + page - 1) & ~(page - 1)) ||
            address > UINT64_MAX - ((mode.bytes + page - 1) & ~(page - 1)))""")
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


def stage_public(directory):
    """Common no-copy presenter used outside the plugin, with public Metal."""
    bundle = stage(directory)
    inc = bundle["NativeRotation.inc"]
    for kind in ("Bgra", "Half"):
        matcher = "pipeline(nx" + kind
        if inc.count(matcher) != 2:
            raise ValueError("unexpected cold or warm pipeline call")
        inc = inc.replace(matcher, "nxPublicPipeline(nx" + kind)
    adapter = (HERE / "MetalPipeline.inc").read_text(encoding="ascii")
    entry = "    void prepareRotation() { nxPrepare(); }"
    presenter = change(bundle["GpuScanoutPresenter.h"], entry, entry + """
    bool prepareDesktop() {
        nxPrepare();
        return ready() && nxBgra_ && nxHalf_ && nxCodes_[0] && nxCodes_[1];
    }
    Result rotateDesktop(const Frame &frame, bool (*begin)(void *), void *ctx) {
        if (!ready() || !begin || !ctx) return kBadScanout;
        return nxRotate(frame, begin, ctx);
    }""")
    return {"GpuScanoutPresenter.h": presenter,
            "RotationLayout.h": bundle["RotationLayout.h"],
            "NativeRotation.inc": adapter + "\n" + inc}


def stage_offscreen(directory):
    """Stage just the desktop-independent test header and local companions."""
    return {**stage_public(directory), "GpuScanoutClient.h": stage(directory)["GpuScanoutClient.h"],
            "presenter_check.mm": (HERE / "presenter_check.mm").read_text(encoding="ascii")}


def stage_desktop(directory):
    """The launch daemon has no fixture transport, test pixels or CPU blitter."""
    return {**stage_public(directory),
            **{name: (HERE / name).read_text(encoding="ascii")
               for name in ("RotationProtocol.h", "DesktopRotation.mm")}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("adreno", type=Path)
    parser.add_argument("output", type=Path, help="new scratch directory")
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--offscreen", action="store_true", help="test without IOService access")
    kind.add_argument("--desktop", action="store_true", help="privileged NX729J desktop worker")
    args = parser.parse_args()
    outputs = (stage_desktop if args.desktop else stage_offscreen if args.offscreen else stage)(args.adreno)
    args.output.mkdir(exist_ok=False)
    for name, text in outputs.items():
        path = args.output / name
        path.parent.mkdir(exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
