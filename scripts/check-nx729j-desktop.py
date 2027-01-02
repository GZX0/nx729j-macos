#!/usr/bin/env python3
"""Read back one installed-Data, Metal desktop image. Never access the phone.

Pass the original R5, signed worker and stage, with the two SHA256 values
from the same kernel-only Actions job. A transport-only check cannot
distinguish a tablet ZAP, an installer or a different Data installation.
"""
import argparse
import json
from pathlib import Path
import runpy
import struct
import zlib

rot = runpy.run_path(str(Path(__file__).with_name("nx729j-rotation-image.py")))
wifi = rot["wifi"]
ufs = wifi["ufs"]
sha, require = wifi["sha"], wifi["require"]
prefix = wifi["repack"]["PREFIX"]


def transport(image):
    require(4096 <= len(image) <= wifi["check"]["BOOT_LIMIT"], "image size")
    size = struct.unpack_from("<I", image, 8)[0]
    require(struct.unpack_from("<I", image, 1580)[0] == 4096 and
            len(image) == 8192 + ((size + 4095) & ~4095) and not any(image[4096 + size:]),
            "wrong v4 signature padding")
    require(not any(image[576:608]), "legacy identifier in the v4 command line")
    require(wifi["check"]["inspect"](image) == 256 << 20, "unexpected FAT size")
    stream = zlib.decompressobj(31)
    arm = stream.decompress(image[4096:4096 + size], 256 << 20)
    require(stream.eof and arm[prefix:prefix+8] == b"UNXNFAT1", "wrong BootShim layout")
    immutable = (sha(image[:8] + image[12:4096]), sha(arm[:16] + arm[24:prefix]), sha(stream.unused_data))
    return immutable, wifi["unpack"](arm[prefix:])


def board_kernel(stage, digest, zap):
    require(sha(stage) == digest, "staged kernel does not match the Actions job")
    require(sha(zap) == ufs["NX729J_ZAP"] and len(zap) == ufs["ZAP_BYTES"], "incorrect board ZAP")
    wifi["check_simple_keystore_kernel"](stage, screen_settings=True)
    if zap in stage:
        require(stage.count(zap) == 1, "ambiguous board ZAP")
        return stage
    return ufs["with_nx729j_zap"](stage, zap)


def read_image(path):
    require(path.is_file() and path.stat().st_size <= wifi["check"]["BOOT_LIMIT"], "invalid boot file")
    return path.read_bytes()


def verify(image, base, stage, worker, kernel_sha256, worker_sha256):
    r5 = read_image(base)
    require(sha(r5) == wifi["R5_SHA"], "expected original R5")
    anchors, raw = transport(r5)
    del r5
    links = wifi["tables"](raw)
    fixed = wifi["fixed_payloads"](raw, links)
    _, original = wifi["read_file"](raw, links, wifi["KERNEL"])
    require(sha(original) == wifi["R5_KERNEL_SHA"], "unexpected R5 kernel")
    zap = bytes(original[15556608:15556608+ufs["ZAP_BYTES"]])
    _, seed = wifi["read_file"](raw, links, wifi["FIXED_PAYLOADS"][2])
    identity = ufs["seed_identity"](seed).encode("ascii")
    _, addon = wifi["read_file"](raw, links, wifi["ADDON"])
    del original, seed, raw, links
    signed = rot["read_client"](worker, worker_sha256)
    expected_addon = rot["append_files"](addon, signed)
    del addon
    require(stage.is_file() and 0 < stage.stat().st_size <= 160 << 20, "invalid kernel size")
    kernel = board_kernel(stage.read_bytes(), kernel_sha256, zap)
    require(kernel.count(identity) == 1, "kernel not bound to installed Data")
    require(all(s in kernel for s in rot["REQUIRED"]), "incomplete rotation ABI")
    expected_kernel = sha(kernel)
    del kernel
    disk = read_image(image)
    digest = sha(disk)
    actual, raw = transport(disk)
    del disk
    require(actual == anchors, "R5 boot header, firmware or DTB changed")
    links = wifi["tables"](raw)
    used = set()

    def read(key):
        cells, data = wifi["read_file"](raw, links, key)
        require(not used.intersection(cells), "overlapping FAT files")
        used.update(cells)
        return cells, data

    for key, retained in fixed.items():
        cells, data = read(key)
        if key == wifi["ADDON"]:
            require(data == expected_addon, "changed firmware, worker or launch daemon")
        else:
            require((cells, sha(data)) == retained, "Data seed, trust or root policy changed")
    _, menu = read(wifi["MENU"])
    require(sha(menu) == rot["PREFERRED_MENU_SHA"], "unexpected menu or boot arguments")
    _, tree = read(wifi["ADT"])
    require(sha(tree) == wifi["WLAN_ADT_SHA"], "wrong NX729J device tree")
    _, stored = read(wifi["KERNEL"])
    zap_offset = ufs["nx729j_zap_slot"](stored, zap, installed=True, desktop=True)
    require(sha(stored) == expected_kernel, "embedded kernel differs from board-adjusted Actions stage")
    wifi["check_daily_defaults"](stored, menu, online=True)
    return dict(image_sha256=digest, stage_sha256=kernel_sha256, embedded_sha256=expected_kernel,
                board_zap_sha256=sha(zap), board_zap_offset=hex(zap_offset),
                gpu_inputs={k: sha256 for k, _, sha256 in ufs["A740_DESKTOP"]},
                worker_sha256=worker_sha256, menu_sha256=sha(menu),
                data_bound=True, fat_free_clusters=links[2:].count(0), hardware_verified=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("image", "base", "stage", "worker"):
        parser.add_argument(name, type=Path)
    for name in ("kernel", "worker"):
        parser.add_argument("--" + name + "-sha256", required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(verify(**vars(args)), indent=2))
    except (ValueError, OSError, struct.error, zlib.error) as exc:
        parser.error(str(exc))
