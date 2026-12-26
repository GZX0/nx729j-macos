#!/usr/bin/env python3
"""Inventory HMT and Kiwi firmware aliases in two local raw FAT16 images.

Usage: python nx729j-wcn-inventory.py bluetooth.img modem.img

The JSON groups allowlisted files by content. Only firmware aliases, categories,
lengths, SHA-256 hashes and counts are reported. No board selection or extraction.
"""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys


BT = {
    "hmtbtfw": r"hmtbtfw(?:10|20)\.tlv",
    "hmtnv10": r"hmtnv10\.(?:bin|b[0-9a-f]{2,3})",
    "hmtnv20": r"hmtnv20\.(?:bin|b[0-9a-f]{2,3})",
}
WIFI = {
    "amss": r"amss(?:20)?\.bin",
    "phy_ucode": r"phy_ucode(?:20)?\.elf",
    "regdb": r"regdb\.bin",
    "bdwlan": r"bdwlan\.(?:elf|e[0-9a-f]{2,3})",
}


def filename(parts, entry):
    """Validate VFAT sequence and short-name checksum before using a long name."""
    short = entry[:11]
    if not parts:
        name = (short[:8].rstrip(b" ") + b"." + short[8:].rstrip(b" ")).rstrip(b".")
        return name.lower().decode("ascii", "replace")
    checksum = 0
    for byte in short:
        checksum = (((checksum & 1) << 7) + (checksum >> 1) + byte) & 255
    chunks = []
    for index, part in enumerate(reversed(parts), 1):
        seq = index | (0x40 if index == len(parts) else 0)
        if part[0] != seq or part[13] != checksum or part[12] or part[26:28] != b"\0\0":
            raise ValueError("invalid VFAT name")
        chunks.append(part[1:11] + part[14:26] + part[28:32])
    name = b"".join(chunks).decode("utf-16le").partition("\0")[0]
    return name.lower() if name.isascii() else ""


class FirmwareVolume:
    """Like package/FatVolume.c, but enumerate aliases and accept a trimmed free tail.

    A17 bluetooth.img contains only 6 MiB of a 64 MiB volume. Check both FATs
    and require every omitted cluster to be free. Never synthesize image bytes.
    """
    def __init__(self, stream):
        self.stream = stream
        size = stream.seek(0, 2)
        boot = self.read(0, 512)
        bps, spc, reserved, copies, root, total, _, fat = struct.unpack_from("<HBHBHHBH", boot, 11)
        total = total or struct.unpack_from("<I", boot, 32)[0]
        if (boot[510:] != b"\x55\xaa" or bps not in (512, 1024, 2048, 4096)
                or not spc or spc & (spc - 1) or not reserved or copies not in (1, 2)
                or not root or not fat or size % bps):
            raise ValueError("invalid FAT header")
        root_start = reserved + copies * fat
        data = root_start + (root * 32 + bps - 1) // bps
        clusters = (total - data) // spc
        if not 4085 <= clusters < 65525 or fat * bps < (clusters + 2) * 2:
            raise ValueError("expected FAT16")
        table = self.read(reserved * bps, (clusters + 2) * 2)
        if copies == 2 and table != self.read((reserved + fat) * bps, len(table)):
            raise ValueError("inconsistent allocation tables")
        self.cluster_size = spc * bps
        self.data_start = data * bps
        present = (size - self.data_start) // self.cluster_size
        if present < 1 or any(table[(present + 2) * 2:]):
            raise ValueError("missing allocated clusters")
        self.fat = struct.unpack(f"<{clusters + 2}H", table)
        self.used = set()
        self.root = self.read(root_start * bps, root * 32)

    def read(self, at, length):
        self.stream.seek(at)
        data = self.stream.read(length)
        if len(data) != length:
            raise ValueError("short read")
        return data

    def chain(self, cluster):
        while True:
            if not 2 <= cluster < min(len(self.fat), 0xfff0) or cluster in self.used:
                raise ValueError("invalid or repeated cluster")
            following = self.fat[cluster]
            if following < 0xfff8 and not 2 <= following < min(len(self.fat), 0xfff0):
                raise ValueError("invalid allocation")
            self.used.add(cluster)
            yield self.read(self.data_start + (cluster - 2) * self.cluster_size, self.cluster_size)
            cluster = following
            if cluster >= 0xfff8:
                return

    def entries(self, parent):
        parts = []
        blocks = [self.root] if parent is None else self.chain(parent)
        for n, block in enumerate(blocks):
            if n * self.cluster_size >= 2 << 20:
                raise ValueError("directory too large")
            for offset in range(0, len(block), 32):
                entry = block[offset:offset + 32]
                if not entry[0]:
                    return
                if entry[0] == 0xe5:
                    parts.clear()
                    continue
                if entry[11] == 0x0f:
                    if len(parts) == 20:
                        raise ValueError("name too long")
                    parts.append(entry)
                    continue
                name = filename(parts, entry)
                parts.clear()
                if not entry[11] & 8:
                    yield name, bool(entry[11] & 16), *struct.unpack_from("<HI", entry, 26)

    def directory(self, *names):
        parent = None
        for wanted in names:
            matches = [c for name, is_dir, c, _ in self.entries(parent) if is_dir and name == wanted]
            if len(matches) != 1:
                raise ValueError("missing or ambiguous firmware directory")
            parent = matches[0]
        return self.entries(parent)

    def digest(self, cluster, size, tlv_type):
        sha = hashlib.sha256()
        left = size
        for block in self.chain(cluster):
            if not left:
                raise ValueError("overlong chain")
            if tlv_type and left == size:
                if size <= 4 or block[0] != tlv_type or int.from_bytes(block[1:4], "little") != size - 4:
                    raise ValueError("invalid TLV header")
            chunk = block[:left]
            sha.update(chunk)
            left -= len(chunk)
        if left:
            raise ValueError("incomplete file")
        return sha.hexdigest()


def inventory(path, dirs, rules):
    if str(path).startswith(("-", "//", "\\")) or "://" in str(path) or not Path(path).is_file():
        raise ValueError("expected local image")
    seen = set()
    groups = {}
    budget = 64 << 20
    with Path(path).open("rb") as stream:
        volume = FirmwareVolume(stream)
        for name, is_dir, cluster, size in volume.directory(*dirs):
            category = next((key for key, pattern in rules.items() if re.fullmatch(pattern, name)), None)
            if not category:
                continue
            budget -= size
            if name in seen or is_dir or not 0 < size <= 16 << 20 or budget < 0:
                raise ValueError("invalid firmware entry")
            seen.add(name)
            tlv_type = 1 if category == "hmtbtfw" else 2 if category.startswith("hmtnv") else 0
            digest = volume.digest(cluster, size, tlv_type)
            groups.setdefault(category, {}).setdefault((size, digest), []).append(name)
    if not groups:
        raise ValueError("no matching firmware")
    result = {}
    for category, files in groups.items():
        rows = [{"aliases": sorted(names), "bytes": size, "sha256": digest}
                for (size, digest), names in sorted(files.items())]
        result[category] = {"count": sum(len(row["aliases"]) for row in rows), "unique": len(rows), "groups": rows}
        if category.startswith(("hmtnv", "bdwlan")):
            variants = [sum(not name.endswith((".bin", ".elf")) for name in row["aliases"]) for row in rows]
            result[category].update(variants=sum(variants), unique_variants=sum(n > 0 for n in variants))
    return result


def main(args):
    if args in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    try:
        bluetooth, modem = args
        report = inventory(bluetooth, ("image",), BT)
        report.update(inventory(modem, ("image", "kiwi"), WIFI))
        print(json.dumps(report, sort_keys=True, indent=2))
        return 0
    except (OSError, ValueError):
        print("Expected two valid local raw FAT16 firmware images (bluetooth.img modem.img).", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
