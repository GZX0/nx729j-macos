#!/usr/bin/env python3
"""Build or independently check the NX729J 26C5035r UFS root. No device I/O."""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import struct
import sys
import tomllib
import uuid

STORAGE = runpy.run_path(str(Path(__file__).with_name("check-nx729j-storage.py")))
DEVICE, PROFILE = STORAGE["DEVICE"], STORAGE["PROFILE"]
NAMES = ("OS", "SystemOS", "App")
MIB = 1 << 20


def require(ok, message):
    if not ok:
        raise ValueError(message)


def policies():
    rows, tables, headers = [], [], []
    for name in NAMES:
        directory = DEVICE / "scripts/policies" / PROFILE / name
        record = json.loads((directory / "verification.json").read_text())
        header = (directory / "manifest.header.bin").read_bytes()
        key = (directory / "trusted-key.bin").read_bytes()
        size = record["image_bytes"]
        count = record["blocks_verified"]
        require(len(header) == 544 and header[:56] == struct.pack(
            "<8s4I2Q16s", b"VROOT01\0", 1, 160, 4096, 0, size, count,
            uuid.UUID(record["volume_uuid"]).bytes), f"{name}: invalid policy")
        require(header[56:88].hex() == record["image_sha256"] and
                header[120:152] == hashlib.sha256(key).digest() and
                header[120:152].hex() == record["trusted_key_sha256"], f"{name}: wrong policy inputs")
        rows.append((name, size, 512, 1, header[56:88]))
        tables.append((name + ".vroot", count * 32, 4096, 3, header[88:120]))
        headers.append(header)
    return rows + tables, headers


def check_stage(folder, headers):
    config = tomllib.loads((folder / "unixnu.toml").read_text())
    entry = config["entry"][0]
    args = entry["args"].split()
    require(config["boot"]["timeout"] == -1 and entry["id"] == "xnu" and
            entry["initrd"] == "Payloads/scratch-data.img", "wrong UFS menu")
    for arg in ("native-source-storage=1", "native-ufs-root=1", "data-persist=2",
                "log=0", "dpu-scanout=0", "backlight=0", "touch=0", "smp=0", "usb=0", "wifi=0",
                "vc-text=1", "native-ufs-coherent=0", "native-ufs-wb=0", "board-clock=0"):
        require([a for a in args if a.partition("=")[0] == arg.partition("=")[0]] == [arg],
                "missing or ambiguous " + arg)
    require(not any(a.partition("=")[0] in {"autoreset", "data-reset", "native-ufs-probe", "nx-wcn-power",
                                             "nx-dma", "nx-kiwi", "nx-rails", "nx-lfw"} or a.startswith("wifi-")
                    for a in args)
            and "confirm_args" not in entry, "unsafe normal entry")
    # The menu generator may prepend recovery or diagnostic entries before the
    # destructive initializer.  Locate it by its stable id instead of relying
    # on a positional index.
    install = next((item for item in config["entry"] if item.get("id") == "install"), None)
    require(install is not None, "expected a separate, confirmed Data initialization entry")
    require(install["id"] == "install" and install["type"] == entry["type"] == "xnu"
            and all(install[k] == entry[k] for k in ("path", "initrd", "args"))
            and install.get("confirm") and len(install["confirm_titles"]) == 1
            and install["confirm_args"] == ["data-reset=1"]
            and len((entry["args"] + " data-reset=1").encode()) <= 1000,
            "expected a separate, confirmed Data initialization entry")
    blob = (folder / "kernel.macho.vroot").read_bytes()
    require(all(blob.count(h) == 1 for h in headers), "wrong boot policies")
    print("UFS boot entry and three pinned policy headers OK")


def check_image(image, rows):
    total = STORAGE["root_size"]()
    require(image.stat().st_size == total, "unexpected root length")
    with image.open("rb") as source:
        header = source.read(4096)
        require(header[:24] == struct.pack("<8sIIQ", b"SHNGROOT", 2, len(rows), total)
                and hashlib.sha256(header[:4064]).digest() == header[4064:], "bad SHNGROOT header")
        offset = MIB
        for index, (name, size, sector, flags, expected) in enumerate(rows):
            start = 24 + 128 * index
            require(header[start:start+128] == struct.pack(
                "<32sQQII32s40x", name.encode(), offset, size, sector, flags, expected),
                f"{name}: incorrect layout or digest")
            source.seek(offset)
            digest = hashlib.sha256()
            remaining = size
            while remaining:
                chunk = source.read(min(remaining, 8 * MIB))
                require(chunk, f"{name}: short read")
                digest.update(chunk)
                remaining -= len(chunk)
            require(digest.digest() == expected, f"{name}: contents differ from policy")
            print(name, size, digest.hexdigest(), flush=True)
            offset += STORAGE["aligned"](size)
        require(offset == total, "unexpected end of root")


def build(rows):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    from unixnu.cli import parser
    from unixnu.config import Context
    from unixnu.ipsw import Ipsw
    from unixnu import userdata

    ctx = Context(parser().parse_args(["build", "userdata", "-D", str(DEVICE), "--os", "macos-27"]))
    windows = ctx.board["userdata"]["windows"]
    require(ctx.work.parent.name == PROFILE and tuple(w["name"] for w in windows) == NAMES,
            "unexpected OS profile")
    source = Ipsw(ctx)
    ctx.args.object = []
    ctx.work.mkdir(parents=True, exist_ok=True)
    for window, row, obj in zip(windows, rows, rows[len(NAMES):]):
        name, size, _, _, expected = row
        image = source.disk_image(window["component"])
        require(userdata.image_size(image) == size, f"{name}: wrong image size")
        table = ctx.work / obj[0]
        digest, hashes = hashlib.sha256(), hashlib.sha256()
        with table.open("wb") as output:
            for chunk in userdata.disk_blocks(image, size):
                require(len(chunk) % 4096 == 0, "unaligned disk read")
                digest.update(chunk)
                data = memoryview(chunk)
                batch = b"".join(hashlib.sha256(data[i:i+4096]).digest()
                                 for i in range(0, len(data), 4096))
                hashes.update(batch)
                output.write(batch)
        require(digest.digest() == expected and hashes.digest() == obj[-1],
                f"{name}: extracted image or hash table differs from pinned policy")
        ctx.args.object.append(f"{obj[0]}={table}")
        print(name, "matched signed policy", flush=True)
    return userdata.build(ctx)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--build", action="store_true", help="run from the pinned UniXNU checkout")
    mode.add_argument("--image", type=Path)
    mode.add_argument("--stage", type=Path, help="folder containing unixnu.toml and kernel.macho.vroot")
    args = parser.parse_args()
    board = tomllib.loads((DEVICE / "board.toml").read_text())
    gib = board["os_overrides"][PROFILE]["payload"]["runtime"]["data_gib"]
    print("Partition, root, spare bytes:", STORAGE["layout"](board, gib))
    rows, headers = policies()
    if args.stage:
        check_stage(args.stage, headers)
    elif args.build or args.image:
        check_image(build(rows) if args.build else args.image, rows)


if __name__ == "__main__":
    main()
