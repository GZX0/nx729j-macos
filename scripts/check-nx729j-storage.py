#!/usr/bin/env python3
"""Check NX729J macOS SHNGROOT v2 + persistent Data geometry without device I/O."""
import argparse
import json
import os
from pathlib import Path
import struct
import tomllib

DEVICE = Path(__file__).resolve().parents[1]
PROFILE = "macos-27.3-26C5035r"
MIB = 1 << 20
GIB = 1 << 30


def aligned(n):
    return (n + MIB - 1) // MIB * MIB


def root_size():
    # unixnu/userdata.py places each raw disk and each hash table at a MiB boundary.
    size = MIB
    for name in ("OS", "SystemOS", "App"):
        path = DEVICE / "scripts/policies" / PROFILE / name / "verification.json"
        policy = json.loads(path.read_text())
        blocks = policy["blocks_verified"]
        if blocks <= 0 or blocks * 4096 != policy["image_bytes"]:
            raise ValueError(f"{name}: unexpected verified-root geometry")
        size += aligned(policy["image_bytes"]) + aligned(blocks * 32)
    return size


def seed_size(path):
    with path.open("rb") as stream:
        magic, version, block, size = struct.unpack("<8sIIQ", stream.read(24))
    if (magic, version, block) != (b"DBRDISK1", 1, 4096) or not size or size % block:
        raise ValueError(f"{path}: invalid packed Data header")
    return size


def store_bytes(gib):
    # RamBlock/PersistOverlay.h windowBlocks: header, bitmap, then Data.
    pages = gib * GIB // 4096
    bitmap = (pages + 32767) // 32768
    return (1 + bitmap + pages) * 4096


def layout(board, gib, seed=None):
    spec = board["userdata"]
    if spec["lba_bytes"] != 4096 or not 3 <= gib <= 1024:
        raise ValueError("expected 4 KiB LBAs and a Data size in 3..1024 GiB")
    capacity = (spec["last_lba"] + 1 - spec["first_lba"]) * 4096
    payload = board["os_overrides"][PROFILE]["payload"]
    args = dict(arg.split("=", 1) for arg in payload["kernel_args"] if "=" in arg)
    reserve = int(args.get("log-reserve", 1024))
    if not 0 <= reserve <= 16384 or (args.get("log") == "1" and reserve < 288):
        raise ValueError("invalid UFS log/export reserve")
    # ShengUfs/NativeUfs.cpp refuses the store if fewer than 1024 blocks remain.
    root = root_size()
    spare = capacity - root - 1024 * 4096 - reserve * MIB - store_bytes(gib)
    if spare < 0:
        raise ValueError(f"Data {gib} GiB overlaps root or reserve by {-spare} bytes")
    if seed is not None:
        actual = seed_size(seed)
        if actual != gib * GIB:
            raise ValueError(f"{seed}: {actual / GIB:g} GiB seed, expected {gib} GiB. "
                             "Keep the original and build a matching seed in a clean output tree.")
    return capacity, root, spare


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=Path)
    parser.add_argument("--print-gib", action="store_true")
    args = parser.parse_args()
    board = tomllib.loads((DEVICE / "board.toml").read_text())
    default = board["os_overrides"][PROFILE]["payload"]["runtime"]["data_gib"]
    try:
        gib = int(os.environ.get("UNIXNU_DATA_GIB") or default)
        capacity, root, spare = layout(board, gib, args.seed)
    except (OSError, ValueError, struct.error) as error:
        parser.error(str(error))
    if args.print_gib:
        print(gib)
    else:
        print(f"NX729J userdata {capacity} B, root {root} B, Data {gib} GiB, "
              f"margin after reserves {spare / GIB:.3f} GiB")


if __name__ == "__main__":
    main()
