#!/usr/bin/env python3
"""Replace only the firmware in an NX729J v4 image with its RAM-only variant."""
import argparse
import gzip
import hashlib
from pathlib import Path
import runpy
import struct
import zlib

check = runpy.run_path(str(Path(__file__).with_name("check-nx729j-boot.py")))
require = check["require"]
UFS = "0d35cd8e-97ea-4f9a-96af-0f0d89f76567"


def decode(image):
    check["inspect"](image)
    compressed, = struct.unpack_from("<I", image, 8)
    dec = zlib.decompressobj(31)
    arm = dec.decompress(image[4096:4096+compressed])
    adr, = struct.unpack_from("<I", arm)
    start = ((adr >> 29) & 3) | (((adr >> 5) & 0x7ffff) << 2)
    end = start + check["FD_SIZE"]
    return arm[:start], arm[start:end], arm[end:], dec.unused_data


def combine(original, donor):
    shim, fd, payload, dtb = decode(original)
    other, new_fd, _, new_dtb = decode(donor)
    require(dtb == new_dtb and shim[:16] + shim[24:] == other[:16] + other[24:],
            "incompatible BootShim or DTB")
    old_files = check["check_fv"](fd)
    new_files = check["check_fv"](new_fd)
    require(old_files.pop(UFS, None) == 0x07 and old_files == new_files,
            "firmware file list must change only by removal of UFSDxe")
    header = bytearray(original[:4096])
    kernel = gzip.compress(shim + new_fd + payload, mtime=0) + dtb
    struct.pack_into("<I", header, 8, len(kernel))
    image = header + kernel + bytes(-len(kernel) % 4096 + struct.unpack_from("<I", header, 1580)[0])
    require(decode(image) == (shim, new_fd, payload, dtb), "unexpected output layout")
    print("Unchanged UNXNFAT1 sha256", hashlib.sha256(payload).hexdigest())
    return image


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("boot", "menu_no_ufs", "output"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    result = combine(args.boot.read_bytes(), args.menu_no_ufs.read_bytes())
    with args.output.open("xb") as stream:
        stream.write(result)
    print(args.output, len(result), hashlib.sha256(result).hexdigest())
