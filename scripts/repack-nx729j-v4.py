#!/usr/bin/env python3
"""Repack the embedded NX729J v4 payload after changing UniXNU arguments.

This is intentionally limited to the embedded FAT payload. It keeps the UEFI
firmware volume and device-tree bytes untouched, then rebuilds the Android v4
header checksum. It does not write a device partition.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import tempfile
import tomllib
import zlib
from pathlib import Path

from uefi_firmware import efi_compressor

MAGIC = b"UNXNFAT1"
CHUNK = 1 << 20
HEADER = struct.Struct("<8sQII")
ENTRY = struct.Struct("<II")
PAGE = 4096
FD_SIZE = 0x300000


def change_args(text: str, added: list[str], removed: list[str], entry_id: str) -> str:
    names = {x.split("=", 1)[0] for x in added} | set(removed)
    blocks = text.split("[[entry]]")
    changed = 0
    out = [blocks[0]]
    for block in blocks[1:]:
        if 'type="xnu"' not in block or f'id="{entry_id}"' not in block:
            out.append("[[entry]]" + block)
            continue
        lines = block.splitlines(keepends=True)
        for i, line in enumerate(lines):
            if not line.startswith("args="):
                continue
            raw = json.loads(line.split("=", 1)[1].strip())
            values = [x for x in raw.split() if x.split("=", 1)[0] not in names]
            values += added
            lines[i] = "args=" + json.dumps(" ".join(values)) + "\n"
            changed += 1
            break
        out.append("[[entry]]" + "".join(lines))
    if changed != 1:
        raise ValueError(f"expected one xnu entry id={entry_id}, changed {changed}")
    return "".join(out)


def unpack(image: bytes) -> tuple[bytes, bytes, bytes, bytes, int]:
    if image[:8] != b"ANDROID!":
        raise ValueError("not an Android boot image")
    kernel_size, ramdisk_size = struct.unpack_from("<II", image, 8)
    if ramdisk_size or struct.unpack_from("<I", image, 40)[0] != 4:
        raise ValueError("expected header-v4 image without ramdisk")
    kernel = image[PAGE:PAGE + kernel_size]
    stream = zlib.decompressobj(31)
    arm = stream.decompress(kernel, 256 << 20)
    if not stream.eof or not arm:
        raise ValueError("invalid compressed kernel")
    dtb = stream.unused_data
    adr = struct.unpack_from("<I", arm, 0)[0]
    start = ((adr >> 29) & 3) | (((adr >> 5) & 0x7ffff) << 2)
    if start < 64 or start + FD_SIZE > len(arm):
        raise ValueError("invalid BootShim offset")
    payload = arm[start + FD_SIZE:]
    magic, logical, chunk, count = HEADER.unpack_from(payload)
    if magic != MAGIC or chunk != CHUNK or count != (logical + CHUNK - 1) // CHUNK:
        raise ValueError("invalid packed payload geometry")
    entries = [ENTRY.unpack_from(payload, HEADER.size + i * ENTRY.size) for i in range(count)]
    raw = bytearray()
    for off, size in entries:
        compressed = payload[off:off + size]
        if len(compressed) != size:
            raise ValueError("truncated packed chunk")
        raw.extend(efi_compressor.EfiDecompress(compressed, len(compressed)))
    return image[:PAGE], arm[:start + FD_SIZE], bytes(raw[:logical]), dtb, start


def pack(raw: bytes) -> bytes:
    if len(raw) % 512 or len(raw) > 1 << 30:
        raise ValueError("payload must be sector aligned and at most 1 GiB")
    count = (len(raw) + CHUNK - 1) // CHUNK
    chunks: list[bytes] = []
    for i in range(count):
        data = raw[i * CHUNK:(i + 1) * CHUNK]
        chunks.append(efi_compressor.EfiCompress(data, len(data)))
    table_end = HEADER.size + ENTRY.size * count
    entries: list[tuple[int, int]] = []
    cursor = table_end
    for c in chunks:
        entries.append((cursor, len(c)))
        cursor += (len(c) + 7) & ~7
    out = bytearray(HEADER.pack(MAGIC, len(raw), CHUNK, count))
    out.extend(b"\0" * (ENTRY.size * count))
    for c in chunks:
        out.extend(c)
        out.extend(b"\0" * ((-len(out)) % 8))
    for i, (off, size) in enumerate(entries):
        struct.pack_into("<II", out, HEADER.size + i * ENTRY.size, off, size)
    out.extend(b"\0" * ((-len(out)) % 4096))
    return bytes(out)


def patch_menu(fat: bytearray, config: str) -> None:
    """Patch the existing short TOML file without asking a FAT library to
    rewrite its nonstandard, preallocated chain."""
    entry = fat.find(b"UNIXNU~1TOM\x20")
    if entry < 0:
        raise ValueError("UniXNU TOML directory entry not found")
    bps, spc = struct.unpack_from("<HB", fat, 11)
    reserved, fats = struct.unpack_from("<HB", fat, 14)
    fat_sectors = struct.unpack_from("<I", fat, 36)[0]
    data_base = (reserved + fats * fat_sectors) * bps
    first = (struct.unpack_from("<H", fat, entry + 20)[0] << 16) | struct.unpack_from("<H", fat, entry + 26)[0]
    old_size = struct.unpack_from("<I", fat, entry + 28)[0]
    start = data_base + (first - 2) * spc * bps
    encoded = config.encode()
    if len(encoded) > old_size:
        raise ValueError(f"menu grew from {old_size} to {len(encoded)} bytes")
    fat[start:start + old_size] = encoded.ljust(old_size, b" ")
    struct.pack_into("<I", fat, entry + 28, len(encoded))


def read_menu(fat: bytes) -> tuple[int, int, int, str]:
    """Return the menu directory entry and its current text from the FAT."""
    entry = fat.find(b"UNIXNU~1TOM\x20")
    if entry < 0:
        raise ValueError("UniXNU TOML directory entry not found")
    bps, spc = struct.unpack_from("<HB", fat, 11)
    reserved, fats = struct.unpack_from("<HB", fat, 14)
    fat_sectors = struct.unpack_from("<I", fat, 36)[0]
    data_base = (reserved + fats * fat_sectors) * bps
    first = (struct.unpack_from("<H", fat, entry + 20)[0] << 16) | struct.unpack_from("<H", fat, entry + 26)[0]
    old_size = struct.unpack_from("<I", fat, entry + 28)[0]
    start = data_base + (first - 2) * spc * bps
    end = start + old_size
    if end > len(fat):
        raise ValueError("truncated UniXNU TOML file")
    return entry, start, old_size, fat[start:end].rstrip(b" \0").decode("ascii")


def validate_daily_menu(text: str) -> None:
    """Reject the destructive/setup menu that full builds generate by default."""
    config = tomllib.loads(text)
    entries = config.get("entry", [])
    if config.get("boot", {}).get("default") != "shutdown":
        raise ValueError("daily menu must default to shutdown")
    if [entry.get("id") for entry in entries] != ["xnu", "shutdown"]:
        raise ValueError("daily menu must contain only macOS and Power off")
    xnu, off = entries
    if xnu.get("type") != "xnu" or xnu.get("title") != "macOS":
        raise ValueError("daily menu has an invalid macOS entry")
    if "data-reset=1" in xnu.get("args", "") or any(key in text for key in ("id=\"install\"", "id=\"reset\"")):
        raise ValueError("daily menu contains a destructive entry")
    if off != {"id": "shutdown", "title": "Power off", "type": "action", "action": "shutdown"}:
        raise ValueError("daily menu has an invalid shutdown entry")
    if len(xnu.get("args", "").encode("ascii")) > 1000:
        raise ValueError("daily macOS arguments exceed the UniXNU limit")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--kernel-arg", action="append", default=[])
    parser.add_argument("--remove-arg", action="append", default=[])
    parser.add_argument("--entry-id", default="record")
    parser.add_argument("--menu-file", type=Path,
                        help="replace the embedded menu with this validated daily TOML")
    args = parser.parse_args()
    if args.output.exists():
        parser.error("choose a new output path")
    header, prefix, raw, dtb, start = unpack(args.source.read_bytes())
    with tempfile.TemporaryDirectory(prefix="nx729j-v4-") as directory:
        fat = Path(directory) / "payload.img"
        fat.write_bytes(raw)
        # The FAT is intentionally preallocated by the NX729J packer. Directly
        # patch the existing directory entry so its unusual cluster chain stays
        # intact.
        fat_bytes = bytearray(fat.read_bytes())
        entry = fat_bytes.find(b"UNIXNU~1TOM\x20")
        if entry < 0:
            raise ValueError("UniXNU TOML directory entry not found")
        bps, spc = struct.unpack_from("<HB", fat_bytes, 11)
        reserved, fats = struct.unpack_from("<HB", fat_bytes, 14)
        fat_sectors = struct.unpack_from("<I", fat_bytes, 36)[0]
        data_base = (reserved + fats * fat_sectors) * bps
        first = (struct.unpack_from("<H", fat_bytes, entry + 20)[0] << 16) | struct.unpack_from("<H", fat_bytes, entry + 26)[0]
        old_size = struct.unpack_from("<I", fat_bytes, entry + 28)[0]
        start = data_base + (first - 2) * spc * bps
        raw_config = bytes(fat_bytes)
        # Read the fixed-size file from the FAT image before replacing it.
        config = raw_config[start:start + old_size].rstrip(b" \0").decode()
        if args.menu_file:
            config = args.menu_file.read_text(encoding="ascii")
            validate_daily_menu(config)
        else:
            config = change_args(config, args.kernel_arg, args.remove_arg, args.entry_id)
        encoded = config.encode()
        if len(encoded) > old_size:
            raise ValueError(f"menu grew from {old_size} to {len(encoded)} bytes")
        fat_bytes[start:start + old_size] = encoded.ljust(old_size, b" ")
        struct.pack_into("<I", fat_bytes, entry + 28, len(encoded))
        fat.write_bytes(fat_bytes)
        raw = bytes(fat_bytes)
    packed = pack(raw)
    arm = bytearray(prefix + packed)
    # The ARM64 image header carries its uncompressed image size at offset 16.
    # The packed FAT can change the compressed representation and therefore
    # this field must follow the new uncompressed length.
    struct.pack_into("<Q", arm, 16, len(arm))
    compressor = zlib.compressobj(9, zlib.DEFLATED, 31)
    kernel = compressor.compress(arm) + compressor.flush() + dtb
    out_header = bytearray(header)
    struct.pack_into("<I", out_header, 8, len(kernel))
    digest = hashlib.sha1()
    digest.update(kernel)
    digest.update(struct.pack("<I", len(kernel)))
    digest.update(struct.pack("<I", 0))
    digest.update(struct.pack("<I", 0))
    out_header[576:608] = digest.digest() + bytes(12)
    with args.output.open("wb") as stream:
        stream.write(out_header)
        stream.write(kernel)
        stream.write(b"\0" * ((-len(kernel)) % PAGE))
    print(f"{args.output} {args.output.stat().st_size} bytes sha256 {hashlib.sha256(args.output.read_bytes()).hexdigest()}")


if __name__ == "__main__":
    main()
