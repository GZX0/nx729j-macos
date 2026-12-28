#!/usr/bin/env python3
"""Add an opt-in KeyStore service test to the original NX729J R5 menu.

Run with just the source for an in-memory round trip. A second path creates
a new private boot image. No device access, account edits or kernel changes.
"""
import argparse
from pathlib import Path
import runpy
import struct
import tomllib
import zlib


wifi = runpy.run_path(str(Path(__file__).with_name("nx729j-wifi-image.py")))
require, sha = wifi["require"], wifi["sha"]
R5_SHA = "cae66f9442fa7cd169236e5904c919a975c15f735ddda673db7f4b239ce5f3f8"
MENU_SHA = "1c4370141f86f2646784bf5fc74a5e437a0eebe10f2fe8dd23f7c8fd87ac5745"
CLUSTER = wifi["CLUSTER"]
MENU = wifi["MENU"]


def edit_menu(source, *, ssh_on_boot=False):
    # Pin the entire file, including all fallback and account policy tokens.
    require(sha(source) == MENU_SHA, "unexpected R5 menu")
    cfg = tomllib.loads(source.decode("ascii"))
    entries = cfg["entry"]
    require(cfg["boot"] == {"timeout": -1, "fallback_timeout": 120, "default": "shutdown"}
            and [e["id"] for e in entries] == ["xnu", "record", "native", "linuxfw", "shutdown"]
            and entries[-1]["action"] == "shutdown" and b"reset" not in source, "unsafe boot menu")
    record = entries[1]
    args = record["args"].split()
    required = {"wifi=5", "nx-dma=1", "nx-wcn-power=1", "ethernet=1", "log-wifi=1", "log=1",
                "buttons=2", "nx-touch=2", "data-persist=2", "aks=1", "dpu-scanout=0",
                "dpu-ubwc=0", "dpu-vblank=0"}
    require(required <= set(args), "incompatible R5 profile")
    # Scanout is off. Trade its unused options for service registration only.
    args.remove("dpu-ubwc=0")
    args.remove("dpu-vblank=0")
    args.append("offline-key-events=1")
    require(len({a.partition("=")[0] for a in args}) == len(args), "duplicate boot argument")
    test = dict(record, id="keystore", title="macOS - KeyStore SSH", args=" ".join(args))
    at = source.rindex(b"[[entry]]")
    block = "[[entry]]\n" + "".join(f'{k}="{v}"\n' for k, v in test.items())
    result = source[:at] + block.encode("ascii") + source[at:]
    entries.insert(-1, test)
    require(tomllib.loads(result.decode("ascii")) == cfg and len(entries) == 6
            and all(len(e["args"]) <= 1000 for e in entries[:-1])
            and len(result) <= 3 * CLUSTER, "unexpected menu content or length")
    return wifi["ssh_menu"](result) if ssh_on_boot else result


def write_menu(raw, cells, payload):
    # Entry 2 starts before the final cluster. Follow the original FAT
    # chain, including its non-contiguous last cluster. Never resize it.
    require(len(cells) == 3 and len(set(cells)) == 3 and 2 * CLUSTER < len(payload) <= 3 * CLUSTER,
            "unexpected menu extent")
    for i, cell in enumerate(cells):
        start = wifi["offset"](cell)
        raw[start:start + CLUSTER] = payload[i * CLUSTER:(i + 1) * CLUSTER].ljust(CLUSTER, b"\0")
    struct.pack_into("<I", raw, MENU[0] + 28, len(payload))


def update_fat(raw, *, ssh_on_boot=False):
    links = wifi["tables"](raw)
    cells, old = wifi["read_file"](raw, links, MENU)
    new = edit_menu(old, ssh_on_boot=ssh_on_boot)
    require(len(cells) == 3, "unexpected menu extent")
    start = wifi["offset"](cells[-1])
    require(not any(raw[start + len(old) - 2 * CLUSTER:start + CLUSTER]), "nonzero menu slack")
    write_menu(raw, cells, new)
    return cells, old, new


def verify_fat(raw, original_sha, cells, old, new):
    require(wifi["read_file"](raw, wifi["tables"](raw), MENU) == (cells, new),
            "menu FAT readback failed")
    # Undo exactly the permitted edits in the decoded copy to check every
    # other byte, including the kernel, Data seed and all directory metadata.
    start = wifi["offset"](cells[-1])
    require(not any(raw[start + len(new) - 2 * CLUSTER:start + CLUSTER]), "modified menu slack")
    write_menu(raw, cells, old)
    require(sha(raw) == original_sha, "non-menu FAT bytes changed")


def build(source, output=None, *, ssh_on_boot=False):
    require(output is None or not output.exists(), "refusing to overwrite an existing file")
    require(source.stat().st_size <= wifi["check"]["BOOT_LIMIT"], "oversize boot image")
    header, arm, dtb = wifi["repack"]["read_image"](source, R5_SHA)
    prefix = arm[:wifi["repack"]["PREFIX"]]
    raw = wifi["unpack"](arm[len(prefix):])
    del arm
    original_sha = sha(raw)
    if ssh_on_boot:
        _, kernel = wifi["read_file"](raw, wifi["tables"](raw), wifi["KERNEL"])
        wifi["check_ssh_kernel"](kernel)
        del kernel
    cells, old, new = update_fat(raw, ssh_on_boot=ssh_on_boot)
    image = wifi["encode"](header, prefix, dtb, raw)
    del raw
    # Recompression can change only the two transport lengths outside the
    # packed FAT. encode() also enforces v4 geometry, FV and boot_a capacity.
    length, = struct.unpack_from("<I", image, 8)
    require(image[:8] == header[:8] and image[12:4096] == header[12:]
            and image[4096 + length:] == bytes(-length % 4096 + 4096), "boot header or padding changed")
    stream = zlib.decompressobj(31)
    arm = stream.decompress(image[4096:4096 + length])
    require(stream.eof and stream.unused_data == dtb and arm[:16] == prefix[:16]
            and arm[24:len(prefix)] == prefix[24:], "BootShim, UEFI or DTB changed")
    verify_fat(wifi["unpack"](arm[len(prefix):]), original_sha, cells, old, new)
    digest = sha(image)
    if output is not None:
        with output.open("xb") as f:
            f.write(image)
        require(sha(output.read_bytes()) == digest, "output file mismatch")
    print("Menu bytes", len(new), "XNU args", [len(e["args"]) for e in tomllib.loads(new.decode())["entry"][:-1]])
    print(output or "In-memory only", len(image), "SHA256", digest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path, nargs="?", help="new image path (omit to verify in memory)")
    parser.add_argument("--ssh-on-boot", action="store_true",
                        help="enable macOS Remote Login on every boot of entries 2 and 5")
    options = parser.parse_args()
    build(options.source, options.output, ssh_on_boot=options.ssh_on_boot)
