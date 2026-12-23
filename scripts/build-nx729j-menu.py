#!/usr/bin/env python3
"""Build a tiny NX729J menu test using UniXNU's own firmware and boot image code."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tomllib
from types import SimpleNamespace

DEVICE = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("core", "uefi", "soc", "out"):
        parser.add_argument("--" + name, required=True, type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    sys.path.insert(0, str(args.core / "scripts"))
    from unixnu import bootimg, firmware

    board = tomllib.loads((DEVICE / "board.toml").read_text())
    out = args.out
    out.mkdir(parents=True, exist_ok=True)
    # The upstream driver expects a merged tree. Use the core directly and
    # resolve the one device preflight script from this checkout.
    board["firmware"]["preflight"] = [str(DEVICE / "scripts/prepare-nx729j-uefi.py")]
    ctx = SimpleNamespace(board=board, device=DEVICE, tree=args.core, work=out,
                          logs=out / "logs", jobs=min(os.cpu_count() or 2, 8),
                          args=SimpleNamespace(skip_preflight=False),
                          option=lambda _, env: os.environ.get(env))
    edk2 = args.uefi / "Mu_Basecore"
    fd = firmware.build(ctx, None, args.uefi, edk2)
    os.environ["PATH"] = str(edk2 / "BaseTools/Source/C/bin") + os.pathsep + os.environ["PATH"]
    dtb = out / "nx729j.dtb"
    subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-i", args.soc / "dts",
                    "-o", dtb, DEVICE / "dts/nx729j.dts"], check=True)
    fat = out / "menu.fat"
    config = DEVICE / "firmware/nx729j/menu.toml"
    with fat.open("wb") as f:
        f.truncate(16 * 1024 * 1024)
    subprocess.run(["mformat", "-i", fat, "-v", "NX729JTEST", "::"], check=True)
    subprocess.run(["mmd", "-i", fat, "::/EFI", "::/EFI/UniXNU"], check=True)
    subprocess.run(["mcopy", "-i", fat, config, "::/EFI/UniXNU/unixnu.toml"], check=True)
    bootimg.build(ctx, args.uefi, fd, dtb, fat, out / "nx729j-menu.img")


if __name__ == "__main__":
    main()
