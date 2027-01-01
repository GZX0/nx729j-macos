#!/usr/bin/env python3
"""Generate one NX729J.BIN in a local staging folder. Never open a device."""
import argparse
from pathlib import Path
import zlib


def pattern():
    return bytes(((n * 73 + (n >> 3) + (n >> 8) * 37 + 0x29) ^ (k * 157)) & 255
                 for k in range(128) for n in range(512))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Existing staging directory")
    parser.add_argument("--check", action="store_true", help="Compare an existing marker instead of creating it")
    args = parser.parse_args()
    folder = args.directory.resolve(strict=True)
    if not folder.is_dir():
        parser.error("need a directory")
    path = folder / "NX729J.BIN"
    data = pattern()
    if args.check:
        if path.is_symlink() or not path.is_file() or path.stat().st_size != len(data):
            parser.error("need a regular 64 KiB NX729J.BIN file")
    else:
        try:
            with path.open("xb") as file:
                file.write(data)
        except FileExistsError:
            parser.error("marker already exists, use --check")
    with path.open("rb") as file:
        if file.read(len(data)+1) != data:
            parser.error("marker did not match")
    print(f"NX729J.BIN  bytes={len(data)}  crc32={zlib.crc32(data):08x}")


if __name__ == "__main__":
    main()
