#!/usr/bin/env python3
"""Repack the pinned SMMU handoff image for storage reports or a manual UFS boot."""
import argparse
import gzip
import hashlib
from pathlib import Path
import runpy
import struct
import tomllib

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
    removed = omit | switches.keys()
    args = [a for a in entry["args"].split() if a.partition("=")[0] not in removed]
    args.extend(f"{k}={v}" for k, v in switches.items())
    keys = [a.partition("=")[0] for a in args]
    require(len(keys) == len(set(keys)) and not {"native-ufs-probe", "autoreset", "data-reset"} & set(keys)
            and {"data-persist=2", "native-source-storage=1", "native-ufs-root=1",
                 "apfs-boot-shim=1", "gpu-addon=1", "offline-legacy-gop=1"} <= set(args),
            "unsafe or incomplete UFS settings")
    return " ".join(args)


def console_menu(raw, title, direct, manual):
    normal = boot_args(raw)
    # Override the sheng defaults in BootWatchdogPolicy.c and mirror the
    # kernel console onto the firmware framebuffer until display takeover.
    limits = ("vc-text=1 board-clock=0 platform-sleep=0 cpufreq-boost=0 "
              "thermal=0 thermal-level=0 boot-payload-release=0")
    config = '''version = 1
[boot]
timeout = -1
fallback_timeout=120
default = "shutdown"
[kits]
autoload=false
'''
    for delay in (0, 3, 12):
        if delay:
            label = f"UFS stop {delay}s"
            cmd = f"{BASE} {limits} native-ufs-probe=13 native-ufs-stats-delay={delay}"
        else:
            label = "macOS 27.3 - text console"
            cmd = f"{normal} {limits}"
        ident = f"stats{delay}" if delay else "xnu"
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
    config += '''[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''
    parsed = tomllib.loads(config)
    require("data-reset" not in config and "native-ufs-probe" not in parsed["entry"][0]["args"],
            "unexpected reset or probe")
    data = config.encode()
    require(len(data) <= len(raw), f"menu needs {len(data)} B, have {len(raw)}")
    return data.ljust(len(raw), b" ")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--console", action="store_true",
                        help="text console boot and two timed read-only checkpoints, no erase option")
    args = parser.parse_args()
    header, arm, dtb = repack["read_image"](args.source, SOURCE)
    prefix = repack["PREFIX"]
    result = bytearray(arm[:prefix])
    builder = console_menu if args.console else menu
    result.extend(repack["patch_payload"](arm[prefix:], menu_builder=builder))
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
