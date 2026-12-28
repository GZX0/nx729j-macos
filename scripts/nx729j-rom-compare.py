#!/usr/bin/env python3
"""Compare device firmware in local unpacked NX729J ROM packages.

Usage:
  python nx729j-rom-compare.py LEFT RIGHT
  python nx729j-rom-compare.py --snapshot DIR
  python nx729j-rom-compare.py --baseline FILE DIR

Use a package directory containing images/ or the images directory itself.
modem.img and bluetooth.img must be raw FAT16 images. Save the JSON printed by
--snapshot before deleting a package. It contains only allowlisted filenames,
byte counts and SHA-256 digests. --baseline uses that file as the left side of
the normal comparison. The file is validated but not authenticated.
Hash equality alone does not establish provenance or hardware compatibility.
"""
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import runpy
import stat
import sys


FAT = runpy.run_path(str(Path(__file__).with_name("nx729j-wcn-inventory.py")))
# Only access known package images. Never walk a ROM tree or read account,
# userdata, calibration, identity or modem NV partitions.
IMAGES = (
    "modem", "bluetooth", "dsp", "qupfw", "boot", "init_boot", "vendor_boot",
    "dtbo", "vendor", "vendor_dlkm", "odm", "system_dlkm", "uefi", "xbl",
    "xbl_config", "abl", "aop", "aop_config", "devcfg", "cpucp",
)
IMAGE_NAMES = {stem + ".img" for stem in IMAGES}
REQUIRED_IMAGES = {"modem.img", "bluetooth.img"}
MAX_BASELINE_BYTES = 8 << 20
FIRMWARE = {
    "kiwi": ("modem.img", ("image", "kiwi"), {
        **FAT["WIFI"], "msc": r"data(?:20)?\.msc", "trace": r"qdss_trace_config_v[12]\.cfg",
    }),
    "hmt": ("bluetooth.img", ("image",), {
        **FAT["BT"], "version": r"hmtbtfw(?:10|20)\.ver",
    }),
    "adsp": ("modem.img", ("image",), {
        "segments": r"adsp\.(?:mdt|b[0-9]{2,3})", "services": r"adsp(?:r|s|ua)\.jsn",
    }),
    "adsp_dtb": ("modem.img", ("image",), {"segments": r"adsp_dtb\.(?:mdt|b[0-9]{2,3})"}),
}


def checked(path, directory=False):
    """Reject symlinks, junctions and special files before opening an image."""
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    valid = stat.S_ISDIR if directory else stat.S_ISREG
    if not valid(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError("unexpected file type")
    return True


def image_digest(path):
    sha = hashlib.sha256()
    size = 0
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            sha.update(chunk)
            size += len(chunk)
    if not size:
        raise ValueError("empty image")
    return {"bytes": size, "sha256": sha.hexdigest()}


def local_path(name):
    if str(name).startswith(("-", "//", "\\")) or "://" in str(name):
        raise ValueError("expected local path")
    return Path(name)


def snapshot(root):
    root = local_path(root)
    if not checked(root, directory=True):
        raise ValueError("missing directory")
    if checked(root / "images", directory=True):
        root /= "images"
    images = {}
    for stem in IMAGES:
        name = stem + ".img"
        if checked(root / name):
            images[name] = image_digest(root / name)
        elif name in REQUIRED_IMAGES:
            raise ValueError("missing firmware image")

    result = {"images": images}
    for family, (name, dirs, rules) in FIRMWARE.items():
        groups = FAT["inventory"](root / name, dirs, rules)
        # Preserve each board alias even when several reference identical bytes.
        result[family] = {
            alias: {"bytes": row["bytes"], "sha256": row["sha256"]}
            for category in groups.values() for row in category["groups"]
            for alias in row["aliases"]
        }
    return result


def unique_fields(pairs):
    record = dict(pairs)
    if len(record) != len(pairs):
        raise ValueError("duplicate JSON field")
    return record


def validate_snapshot(data):
    # All keys and values will be echoed in the diff. Accept only fields the
    # inventory can emit, including aliases with the same bytes under two names.
    if not isinstance(data, dict) or data.keys() != {"images", *FIRMWARE}:
        raise ValueError("invalid firmware families")
    for family in ("images", *FIRMWARE):
        records = data[family]
        if not isinstance(records, dict) or not records:
            raise ValueError("missing inventory")
        if family == "images":
            if not REQUIRED_IMAGES <= records.keys() <= IMAGE_NAMES:
                raise ValueError("invalid image list")
        else:
            image, _, rules = FIRMWARE[family]
            budget = min(64 << 20, data["images"][image]["bytes"])
        for name, row in records.items():
            if (not isinstance(row, dict) or row.keys() != {"bytes", "sha256"}
                    or type(row["bytes"]) is not int or not 0 < row["bytes"] < 1 << 63
                    or not isinstance(row["sha256"], str)
                    or not re.fullmatch(r"[0-9a-f]{64}", row["sha256"])):
                raise ValueError("invalid digest record")
            size = row["bytes"]
            if family == "images":
                if name in REQUIRED_IMAGES and size % 512:
                    raise ValueError("unaligned firmware image")
                continue
            category = next((k for k, pattern in rules.items() if re.fullmatch(pattern, name)), None)
            budget -= size
            if (not category or size > 16 << 20 or budget < 0
                    or category.startswith(("hmtbtfw", "hmtnv")) and size <= 4):
                raise ValueError("invalid firmware entry")
    return data


def load_baseline(name):
    path = local_path(name)
    if not checked(path):
        raise ValueError("missing baseline")
    with path.open("rb") as stream:
        raw = stream.read(MAX_BASELINE_BYTES + 1)
    if len(raw) > MAX_BASELINE_BYTES:
        raise ValueError("oversized baseline")
    # json.loads accepts UTF-8 and Windows PowerShell's UTF-16 redirection.
    return validate_snapshot(json.loads(raw, object_pairs_hook=unique_fields))


def compare(left, right):
    report = {}
    for family, before in left.items():
        after = right[family]
        files = {}
        for name in sorted(before.keys() | after.keys()):
            a, b = before.get(name), after.get(name)
            if a is None:
                status = "added"
            elif b is None:
                status = "removed"
            else:
                status = "same" if a == b else "changed"
            files[name] = {"status": status, "left": a, "right": b}
        report[family] = {"counts": Counter(row["status"] for row in files.values()), "files": files}
    return report


def main(args):
    if args in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    try:
        if len(args) == 2 and args[0] == "--snapshot":
            report = validate_snapshot(snapshot(args[1]))
        elif len(args) == 3 and args[0] == "--baseline":
            report = compare(load_baseline(args[1]), snapshot(args[2]))
        else:
            left, right = args
            report = compare(snapshot(left), snapshot(right))
    except (OSError, ValueError, RecursionError, OverflowError):
        print("Invalid arguments, firmware package or snapshot. See --help.", file=sys.stderr)
        return 2
    print(json.dumps(report, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
