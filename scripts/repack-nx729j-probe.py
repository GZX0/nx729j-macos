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


def read_image(path, digest):
    data = path.read_bytes()
    require(hashlib.sha256(data).hexdigest() == digest, f"unexpected build: {path}")
    kernel, = struct.unpack_from("<I", data, 8)
    stream = zlib.decompressobj(31)
    arm = stream.decompress(data[4096:4096+kernel])
    return data[:4096], arm, stream.unused_data


def probe_config(raw):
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
    new = f'''version = 1
[boot]
timeout = 12
default = "xnu"
[ui]
title = "NX729J - macOS 27.3 XNU test"
[kits]
autoload = false
[[entry]]
id = "xnu"
title = "Start XNU (no root volume)"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{args}"
[[entry]]
id = "reset"
title = "Restart"
type = "action"
action = "reset"
[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''.encode()
    require(len(new) <= len(raw), "menu grew beyond the existing FAT file")
    return new.ljust(len(raw), b" ")


def patch_payload(payload):
    check["check_chunks"](payload)
    count, = struct.unpack_from("<I", payload, 20)
    result = bytearray(payload[:24 + 8 * count])
    changed = 0
    for index in range(count):
        pos = 24 + 8 * index
        off, length = struct.unpack_from("<II", payload, pos)
        chunk = payload[off:off+length]
        block = efi.EfiDecompress(chunk, length)
        start = block.find(b"version = 1\n[boot]\n")
        if start >= 0:
            # The source SHA pins the layout. Keep the FAT chain and file size unchanged.
            end = block.index(b"\0", start)
            block = block[:start] + probe_config(block[start:end]) + block[end:]
            chunk = efi.EfiCompress(block, len(block))
            require(efi.EfiDecompress(chunk, len(chunk)) == block, "EFI round trip failed")
            changed += 1
        struct.pack_into("<II", result, pos, len(result), len(chunk))
        result.extend(chunk)
        result.extend(bytes(-len(result) % 8))
    require(changed == 1, "expected exactly one UniXNU menu")
    result.extend(bytes(-len(result) % 4096))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("menu", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    header, original, dtb = read_image(args.source, SOURCE)
    _, menu, menu_dtb = read_image(args.menu, MENU)
    require(dtb == menu_dtb and original[:16] + original[24:SHIM] ==
            menu[:16] + menu[24:SHIM], "different BootShim or DTB")
    arm = bytearray(menu[:PREFIX])
    arm.extend(patch_payload(original[PREFIX:]))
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
