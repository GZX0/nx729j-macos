#!/usr/bin/env python3
"""Repack the pinned SMMU handoff image for storage reports or a manual UFS boot."""
import argparse
from functools import partial
import gzip
import hashlib
from pathlib import Path
import runpy
import struct
import tomllib
import zlib

repack = runpy.run_path(str(Path(__file__).with_name("repack-nx729j-probe.py")))
require = repack["require"]
SOURCE = "1b2ac2eb6a2ebdcfbb0269a9674bd78829917d3dd30fe6f0788de691b91d1bc4"
REPORTS = ((11, "UFS root check"), (12, "UFS media list"), (7, "SMMU info"))
BASE = ("-v serial=3 debug=0x14e kt_fixed_zones=120 -no_slto_panic use_contiguous_hint=0 "
        "native-source-storage=1 native-ufs-root=1 native-ufs-diagnostics=1 "
        "native-ufs-coherent=0 native-ufs-wb=0 data-persist=0 log=0 "
        "usb=0 dpu-scanout=0 backlight=0 wifi=0 bluetooth=0 touch=0 "
        "audio=0 adsp=0 gpu-power=0 gpu-metal=0 fb-gpu=0 timebase-hz=24000000 uefi-watchdog=1")


def menu(raw, title, direct, manual):
    entry = tomllib.loads(raw.decode())["entry"][0]
    require(entry["title"] == "macOS 27.3 - UFS" and entry["path"] == "Payloads/kernel.macho"
            and entry["initrd"] == "Payloads/scratch-data.img", "unexpected input")
    config = '''version = 1
[boot]
timeout = -1
fallback_timeout = 120
default = "shutdown"
[ui]
title = "NX729J - storage reports"
[kits]
autoload = false
'''
    for level, label in REPORTS:
        config += f'''[[entry]]
id = "probe{level}"
title = "{label}"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{BASE} native-ufs-probe={level}"
'''
    config += '''[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''
    parsed = tomllib.loads(config)
    require(parsed["boot"]["default"] == "shutdown" and len(parsed["entry"]) == 4,
            "bad diagnostic menu")
    data = config.encode()
    require(len(data) <= len(raw), f"menu needs {len(data)} B, have {len(raw)}")
    return data.ljust(len(raw), b" ")


LIMITS = ("vc-text=1 board-clock=0 platform-sleep=0 cpufreq-boost=0 "
          "thermal=0 thermal-level=0 boot-payload-release=0")


def boot_args(raw):
    entry = tomllib.loads(raw.decode())["entry"][0]
    require(entry["id"] == "xnu" and entry["path"] == "Payloads/kernel.macho"
            and entry["initrd"] == "Payloads/scratch-data.img", "unexpected boot entry")
    # Match the media report's UFS settings. RamBlock cannot write a 192 GiB
    # packed seed without a matching read/write overlay. Never reset on normal boot.
    omit = {"armcpu-spi-ipi", "armcpu-self-ipi", "offline-key-events", "offline-hid-input",
            "offline-hid-home", "keyboard", "ca-triple-buffer"}
    switches = {"smp": "0", "usb": "0", "ethernet": "0", "log": "0",
                "native-ufs-coherent": "0", "native-ufs-wb": "0", "native-ufs-diagnostics": "1"}
    removed = omit | switches.keys() | {s.partition("=")[0] for s in LIMITS.split()}
    args = [a for a in entry["args"].split() if a.partition("=")[0] not in removed]
    args.extend(f"{k}={v}" for k, v in switches.items())
    keys = [a.partition("=")[0] for a in args]
    require(len(keys) == len(set(keys)) and not {"native-ufs-probe", "autoreset", "data-reset"} & set(keys)
            and {"data-persist=2", "native-source-storage=1", "native-ufs-root=1",
                 "apfs-boot-shim=1", "gpu-addon=1", "offline-legacy-gop=1"} <= set(args),
            "unsafe or incomplete UFS settings")
    return " ".join(args)


def shim_prefix(payload):
    """Shrink only the pinned FAT32 kernel.macho.gpuaddon to its existing APFS helper."""
    repack["check"]["check_chunks"](payload)
    fat = bytearray()
    for i in range(15):
        offset, size = struct.unpack_from("<II", payload, 24 + 8*i)
        fat.extend(repack["efi"].EfiDecompress(payload[offset:offset+size], size))
    require(struct.unpack_from("<HBHB", fat, 11) == (512, 4, 32, 2)
            and struct.unpack_from("<I", fat, 36)[0] == 1020, "unexpected FAT32 geometry")
    entry = 1067136
    first, size = struct.unpack_from("<HI", fat, entry + 26)
    require(fat[entry:entry+11] == b"KERNEL~1GPU" and first == 6, "unexpected addon entry")
    base = (32 + 2*1020)*512 + (first-2)*2048
    addon = fat[base:base+size]
    require(hashlib.sha256(addon).hexdigest() ==
            "da363f950c6a6dd1dcc8d34d2c80985200b9a666b1b1e59e574ededb1c31fe90",
            "wrong addon extent")
    magic, count, flags, total = struct.unpack_from("<8sIIQ", addon)
    require(magic == b"NGPUADD2" and total == size and count == 373, "unexpected addon header")
    pos, records = 24, []
    for _ in range(count):
        length, mode, unpacked, packed = struct.unpack_from("<IIQQ", addon, pos)
        data = pos + 24 + ((length + 7) & ~7)
        end = data + ((packed + 7) & ~7)
        require(end <= size, "truncated addon")
        if addon[pos+24:pos+24+length] == b"bootshim/apfs_boot_util\0":
            require(mode & 0o111 and len(zlib.decompress(addon[data:data+packed])) == unpacked,
                    "invalid APFS helper")
            records.append(addon[pos:end])
        pos = end
    require(pos == size and len(records) == 1, "expected exactly one boot helper")
    new_size = 24 + len(records[0])
    require(new_size <= 2048, "helper exceeds one FAT cluster")
    clusters = (size + 2047) // 2048
    for table in (32, 32+1020):
        start = table*512 + first*4
        chain = struct.unpack_from(f"<{clusters}I", fat, start)
        require(chain[:-1] == tuple(range(first+1, first+clusters)) and chain[-1] >= 0xffffff8,
                "unexpected FAT chain")
        fat[start:start+clusters*4] = struct.pack("<I", chain[-1]) + bytes(4*(clusters-1))
    require(fat[512:516] == b"RRaA" and fat[996:1000] == b"rrAa", "bad FSInfo")
    free, = struct.unpack_from("<I", fat, 1000)
    struct.pack_into("<I", fat, 1000, free + clusters - 1)
    struct.pack_into("<I", fat, entry+28, new_size)
    fat[base:base+clusters*2048] = (struct.pack("<8sIIQ", magic, 1, flags, new_size)
                                    + records[0]).ljust(clusters*2048, b"\0")
    return bytes(fat)


def console_menu(raw, title, direct, manual, *, install=False, trace=False, shim=False,
                 snapshot=False, timing=False, window=False):
    require(not (snapshot or timing or window) or shim, "SMP tests need the APFS helper")
    require(not (install and (trace or shim)), "trace cannot initialize Data")
    normal = boot_args(raw)
    # Override the sheng defaults in BootWatchdogPolicy.c and mirror the
    # kernel console onto the firmware framebuffer until display takeover.
    config = '''version = 1
[boot]
timeout = -1
fallback_timeout=120
default = "shutdown"
[kits]
autoload=false
'''
    boot = f"{normal} {LIMITS}"
    entries = [("xnu", "macOS 27.3 - text console", boot)]
    if install:
        entries.append(("install", "Initialize macOS Data and boot", boot))
        require(len((boot + " data-reset=1").encode()) <= 1000, "install arguments too long")
    elif trace or shim:
        # ShengAls defaults to off. Recover six bytes for the write-through switch.
        traced = " ".join(a for a in boot.split() if a != "als=0") + " exec-log=1"
        if shim:
            # The APFS shim installer independently imports the addon when GPU loading is off.
            traced = traced.replace("gpu-addon=1", "gpu-addon=0")
        label = "macOS APFS" if shim else "macOS"
        entries = [("xnu", label + " - direct writes", traced + " data-fua=1"),
                   ("cached", label + " - cached writes", traced + " data-fua=0")]
        if snapshot or timing or window:
            # Preserve the real read/write Data mount and APFS boot helper in both paths.
            common = " ".join(a for a in entries[0][2].split()
                              if a not in {"offline-mobile-graphics-client=1", "native-ufs-diagnostics=1"})
            smp = common.replace("smp=0", "smp=1") + " armcpu-spi-ipi=1 armcpu-self-ipi=1"
            if window:
                inside = smp + " memory-outside=0"
                entries = [("xnu", "SMP - main memory", inside),
                           ("quiet", "SMP - graphics", inside.replace("vc-text=1", "vc-text=0").replace("exec-log=1", "exec-log=0"))]
            elif timing:
                # No autoreset: uefi-watchdog=0 skips XNU takeover and leaves the
                # firmware's watchdog unchanged. An armed timer may expire.
                entries = [("xnu", "SMP - firmware timer", smp.replace("uefi-watchdog=1", "uefi-watchdog=0")),
                           ("ping", "SMP - XNU keepalive", smp)]
            else:
                entries = [("stats6", "APFS - stop at 6s", common + " native-ufs-probe=13 native-ufs-stats-delay=6"),
                           ("xnu", "macOS APFS - SMP", smp)]
    else:
        for delay in (3, 12):
            entries.append((f"stats{delay}", f"UFS stop {delay}s",
                            f"{BASE} {LIMITS} native-ufs-probe=13 native-ufs-stats-delay={delay}"))
    for ident, label, cmd in entries:
        keys = [a.partition("=")[0] for a in cmd.split()]
        require(len(cmd.encode()) <= 1000 and len(keys) == len(set(keys)), "bad kernel arguments")
        config += f'''[[entry]]
id="{ident}"
title="{label}"
type="xnu"
path="Payloads/kernel.macho"
initrd="Payloads/scratch-data.img"
args="{cmd}"
'''
        if ident == "install":
            config += '''confirm="Erase macOS Data and initialize from this seed?"
confirm_titles=["Erase Data and boot"]
confirm_args=["data-reset=1"]
'''
    config += '''[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''
    parsed = tomllib.loads(config)
    first, second = parsed["entry"][:2]
    normal = second if snapshot else first
    require(parsed["boot"]["default"] == "shutdown" and "confirm" not in normal
            and normal["id"] == "xnu" and "native-ufs-probe" not in normal["args"]
            and config.count("data-reset") == int(install),
            "unexpected reset or probe")
    if install:
        require(second["args"] == first["args"] and second["confirm"] and
                second["confirm_args"] == ["data-reset=1"], "unsafe install entry")
    data = config.encode()
    require(len(data) <= len(raw), f"menu needs {len(data)} B, have {len(raw)}")
    return data.ljust(len(raw), b" ")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--console", action="store_true",
                       help="text console boot and two timed read-only checkpoints, no erase option")
    modes.add_argument("--install", action="store_true",
                       help="text console boot and a separately confirmed macOS Data erase option")
    modes.add_argument("--trace", action="store_true",
                       help="log process starts and exits with write-through and cached Data options")
    modes.add_argument("--shim-only", action="store_true",
                       help="trace boot with only the existing APFS helper in the addon")
    modes.add_argument("--snapshot", action="store_true",
                       help="APFS helper with a timed diagnostic stop and separate SMP boot")
    modes.add_argument("--timing", action="store_true",
                       help="compare untouched firmware timer and inherited watchdog servicing on SMP")
    modes.add_argument("--window", action="store_true",
                       help="SMP with memory outside DarwinBoot's main window excluded")
    args = parser.parse_args()
    header, arm, dtb = repack["read_image"](args.source, SOURCE)
    prefix = repack["PREFIX"]
    result = bytearray(arm[:prefix])
    builder = menu
    shim = args.shim_only or args.snapshot or args.timing or args.window
    if args.console or args.install or args.trace or shim:
        builder = partial(console_menu, install=args.install, trace=args.trace,
                          shim=shim, snapshot=args.snapshot, timing=args.timing, window=args.window)
    payload = arm[prefix:]
    replacement = shim_prefix(payload) if shim else None
    result.extend(repack["patch_payload"](payload, menu_builder=builder, replace_prefix=replacement))
    struct.pack_into("<Q", result, 16, len(result))
    transport = gzip.compress(result, mtime=0) + dtb
    image = bytearray(header)
    struct.pack_into("<I", image, 8, len(transport))
    image.extend(transport)
    image.extend(bytes(-len(transport) % 4096 + struct.unpack_from("<I", header, 1580)[0]))
    repack["check"]["inspect"](image)
    with args.output.open("xb") as f:
        f.write(image)
    print(args.output, len(image), hashlib.sha256(image).hexdigest())


if __name__ == "__main__":
    main()
