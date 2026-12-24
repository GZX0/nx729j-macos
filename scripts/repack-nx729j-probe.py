#!/usr/bin/env python3
"""Pair the tested menu firmware with the exact 26C5035r Actions payload.

Only a diagnostic kernel entry and power controls are exposed. Requires
uefi_firmware==1.17. No USB access. The output contains private build inputs.
"""
import argparse
import gzip
import hashlib
from pathlib import Path
import runpy
import struct
import tomllib
import zlib

from uefi_firmware import efi_compressor as efi

check = runpy.run_path(str(Path(__file__).with_name("check-nx729j-boot.py")))
require = check["require"]
SOURCE = "f720679386d9b4e529c5e45410e2580ed5b1109e24243507a70fcd4241be63e6"
MENU = "2d9ba16e2bfc1045e1e7e7368bbafe2b47c684c1c20af3e912d29af1671d26fc"
SHIM = 336
PREFIX = SHIM + check["FD_SIZE"]
# Contiguous kernel.macho extent in the pinned Actions FAT32 volume only.
KERNEL_OFFSET = 37134336
KERNEL_BYTES = 149078016
KERNEL_IN_FAT = "28d33d5968522f23051ce7bdf4532c97b4675b4bb35524246d32be892d8b9d73"
PLATFORM_TEST = "ba79dc0435d3e8de5a6938989e4b18fc14650496b8f3009887e6ef8795cdbcdd"
PLATFORM_TEST_14 = "26c1e92ca02e431c76d86e8afa7fd813dec23617d0e0902eab4f5b13bbff82c5"
VM_TEST = "96d407fcdbc2c6c9b9c72bbdeaef02c167df2585b019ac2447721720c652f8e3"
RESET_TITLES = {PLATFORM_TEST: "XNU - PE reset test (7s)",
                PLATFORM_TEST_14: "XNU - PE reset test (14s)",
                VM_TEST: "VM 10s - XNU test"}


def read_image(path, digest):
    data = path.read_bytes()
    require(hashlib.sha256(data).hexdigest() == digest, f"unexpected build: {path}")
    kernel, = struct.unpack_from("<I", data, 8)
    stream = zlib.decompressobj(31)
    arm = stream.decompress(data[4096:4096+kernel])
    return data[:4096], arm, stream.unused_data


def probe_config(raw, title=None, direct=False, manual=False):
    require(not (direct and manual), "direct and manual modes are mutually exclusive")
    old = tomllib.loads(raw.decode())
    entry = old["entry"][0]
    require(entry["id"] == "xnu" and entry["path"] == "Payloads/kernel.macho"
            and entry["initrd"] == "Payloads/scratch-data.img", "unexpected boot entry")
    # No root is provisioned. Avoid the sheng panel, radio and persistent storage paths.
    args = ("-v serial=3 debug=0x14e kt_fixed_zones=120 -no_slto_panic use_contiguous_hint=0 "
            "native-source-storage=0 native-ufs-root=0 data-persist=0 log=0 "
            "offline-legacy-register=1 offline-legacy-gop=1 offline-legacy-phase=4 "
            "dpu-scanout=0 backlight=0 touch=0 fingerprint=0 wifi=0 audio=0 "
            "bluetooth=0 gpu-power=0 gpu-metal=0 fb-gpu=0 uefi-watchdog=1")
    timeout = -1 if manual else (0 if direct else 12)
    default = "shutdown" if manual else "xnu"
    fallback = "fallback_timeout = 120\n" if manual else ""
    new = f'''version = 1
[boot]
timeout = {timeout}
{fallback}default = "{default}"
[ui]
title = "NX729J - macOS 27.3 XNU test"
[kits]
autoload = false
[[entry]]
id = "xnu"
title = "{title or 'Start XNU (no root volume)'}"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{args}"
'''.encode()
    if not manual and not direct:
        new += b'''[[entry]]
id = "reset"
title = "Restart"
type = "action"
action = "reset"
'''
    if not direct:
        new += b'''[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''
    result = tomllib.loads(new.decode())
    if direct:
        require([item["type"] for item in result["entry"]] == ["xnu"] and
                result["boot"]["timeout"] == 0, "expected a single immediate XNU entry")
    if manual:
        require(result["boot"] == {"timeout": -1, "default": "shutdown", "fallback_timeout": 120}
                and [item["id"] for item in result["entry"]] == ["xnu", "shutdown"]
                and result["entry"][1]["action"] == "shutdown", "unsafe manual menu")
    require(len(new) <= len(raw), "menu grew beyond the existing FAT file")
    return new.ljust(len(raw), b" ")


def patch_payload(payload, kernel=None, direct=False, manual=False, menu_builder=probe_config,
                  replace_prefix=None):
    check["check_chunks"](payload)
    count, = struct.unpack_from("<I", payload, 20)
    result = bytearray(payload[:24 + 8 * count])
    changed = 0
    previous = hashlib.sha256()
    title = None
    if kernel is not None:
        title = RESET_TITLES.get(hashlib.sha256(kernel).hexdigest())
        require(len(kernel) == KERNEL_BYTES and title is not None,
                "expected a pinned PE_init_platform or vm_mem_bootstrap probe")
    for index in range(count):
        pos = 24 + 8 * index
        off, length = struct.unpack_from("<II", payload, pos)
        chunk = payload[off:off+length]
        block = efi.EfiDecompress(chunk, length)
        original = block
        if replace_prefix is not None:
            offset = index << 20
            part = replace_prefix[offset:offset + len(block)]
            if part:
                block = part + block[len(part):]
        if kernel is not None:
            base = index << 20
            lo = max(base, KERNEL_OFFSET)
            hi = min(base + len(block), KERNEL_OFFSET + KERNEL_BYTES)
            if lo < hi:
                previous.update(block[lo-base:hi-base])
                replacement = kernel[lo-KERNEL_OFFSET:hi-KERNEL_OFFSET]
                block = block[:lo-base] + replacement + block[hi-base:]
        start = block.find(b"version = 1\n[boot]\n")
        if start >= 0:
            # The source SHA pins the layout. Keep the FAT chain and file size unchanged.
            end = block.index(b"\0", start)
            block = block[:start] + menu_builder(block[start:end], title, direct, manual) + block[end:]
            changed += 1
        if block != original:
            chunk = efi.EfiCompress(block, len(block))
            require(efi.EfiDecompress(chunk, len(chunk)) == block, "EFI round trip failed")
        struct.pack_into("<II", result, pos, len(result), len(chunk))
        result.extend(chunk)
        result.extend(bytes(-len(result) % 8))
    require(changed == 1, "expected exactly one UniXNU menu")
    if kernel is not None:
        require(previous.hexdigest() == KERNEL_IN_FAT, "unexpected kernel extent in FAT")
    result.extend(bytes(-len(result) % 4096))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("menu", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--platform-test", "--test-kernel", type=Path, metavar="KERNEL",
                        help="use a pinned no-return PE or VM test kernel")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--direct", action="store_true",
                       help="start XNU immediately, for temporary boot only")
    modes.add_argument("--manual", action="store_true",
                       help="require manual XNU selection and default to power off")
    args = parser.parse_args()
    header, original, dtb = read_image(args.source, SOURCE)
    _, menu, menu_dtb = read_image(args.menu, MENU)
    require(dtb == menu_dtb and original[:16] + original[24:SHIM] ==
            menu[:16] + menu[24:SHIM], "different BootShim or DTB")
    arm = bytearray(menu[:PREFIX])
    arm.extend(patch_payload(original[PREFIX:], args.platform_test.read_bytes()
                             if args.platform_test else None, direct=args.direct, manual=args.manual))
    struct.pack_into("<Q", arm, 16, len(arm))
    kernel = gzip.compress(arm, mtime=0) + dtb
    image = bytearray(header)
    struct.pack_into("<I", image, 8, len(kernel))
    image.extend(kernel)
    image.extend(bytes(-len(kernel) % 4096 + struct.unpack_from("<I", header, 1580)[0]))
    check["inspect"](image)
    with args.output.open("xb") as output:
        output.write(image)
    print(args.output, len(image), hashlib.sha256(image).hexdigest())


if __name__ == "__main__":
    main()
