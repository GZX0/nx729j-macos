#!/usr/bin/env python3
"""Offline verification of the Linux PE artifact, before use on a 96 MiB boot slot."""
import argparse
import hashlib
from pathlib import Path
import struct


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check(folder):
    img = (folder / "nx729j-pe.img").read_bytes()
    cfg = (folder / "pe.config").read_bytes()
    sums = (folder / "build.sha256").read_text().splitlines()
    for filename, blob in (("nx729j-pe.img", img), ("pe.config", cfg)):
        require(f"{hashlib.sha256(blob).hexdigest()}  {filename}" in sums, f"digest mismatch for {filename}")
    lines = cfg.decode().splitlines()
    for option in ("INITRAMFS_FORCE", "DEVTMPFS", "USB_CONFIGFS_ACM", "USB_DWC3", "SCSI_UFS_QCOM",
                   "BLK_DEV_SD", "EFI_PARTITION", "CMDLINE_FORCE", "NVMEM_REBOOT_MODE", "NVMEM_SPMI_SDAM",
                   "USB_DWC3_QCOM", "PHY_SNPS_EUSB2", "PHY_QCOM_EUSB2_REPEATER", "PHY_QCOM_QMP_COMBO",
                   "PHY_QCOM_QMP_UFS", "FB_SIMPLE"):
        require(f"CONFIG_{option}=y" in lines, f"missing built-in CONFIG_{option}")
    require(any(s.startswith('CONFIG_CMDLINE="rdinit=/init ') for s in lines), "unexpected init path")
    require(any(s.startswith('CONFIG_INITRAMFS_SOURCE="') and s.endswith('/out/init.list"') for s in lines),
            "unexpected ramdisk source")
    require(4096 + 0x200040 <= len(img) <= 0x6000000, "unexpected image length")
    magic, size, ramdisk, os_version, header = struct.unpack_from("<8s4I", img)
    require((magic, ramdisk, os_version, header) == (b"ANDROID!", 0, 0, 1584), "bad Android header")
    require(struct.unpack_from("<I", img, 40)[0] == 4 and not any(img[44:4096]), "not the PE v4 format")
    require(4096 + size + (-size % 4096) == len(img) and not any(img[4096 + size:]), "bad kernel padding")
    arm = memoryview(img)[4096:4096 + size]
    require(arm[56:60] == arm[0x200038:0x20003c] == b"ARMd", "missing shim or kernel")
    outer, = struct.unpack_from("<Q", arm, 16)
    inner, = struct.unpack_from("<Q", arm, 0x200010)
    require(outer == inner + 0x200000 and inner > 0, "bad shim size")
    fdt, length = struct.unpack_from(">II", arm, 0x40000)
    require(fdt == 0xd00dfeed and 40 < length <= 0xc0000, "bad DTB")
    tree = bytes(arm[0x40000:0x40000 + length])
    for marker in (b"nubia,nx729j\0", b"qcom,sm8550\0", b"peripheral\0", b"ufshc@1d84000\0"):
        require(marker in tree, f"missing DTB marker {marker!r}")
    print(f"NX729J PE v4, {len(img)} bytes, DTB {length} bytes, SHA256 {hashlib.sha256(img).hexdigest()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    check(parser.parse_args().folder)
