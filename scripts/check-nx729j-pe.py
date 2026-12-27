#!/usr/bin/env python3
"""Offline verification of the Linux PE artifact, before use on a 96 MiB boot slot."""
import argparse
import hashlib
from pathlib import Path
import struct
import zlib


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_init(img):
    # Check the embedded archive itself. A valid kernel config alone doesn't
    # guarantee the intended PID 1 was actually linked into this Image.
    at = 4096 + 0x200000
    while (at := img.find(b"\x1f\x8b\x08", at)) >= 0:
        stream = zlib.decompressobj(31)
        try:
            data = stream.decompress(img[at:at + (2 << 20)], 2 << 20)
        except zlib.error:
            data = b""
        at += 3
        if not stream.eof or not data.startswith(b"070701"):
            continue
        pos = 0
        entries = {}
        while data[pos:pos+6] == b"070701":
            fields = [int(data[i:i+8], 16) for i in range(pos+6, pos+110, 8)]
            end = pos + 110 + fields[11]
            require(fields[11] > 0 and end <= len(data) and data[end-1] == 0, "bad cpio name")
            name = data[pos+110:end-1]
            require(name not in entries, "duplicate cpio entry")
            start = (end + 3) & ~3
            pos = (start + fields[6] + 3) & ~3
            require(pos <= len(data), "truncated cpio")
            entries[name] = fields, data[start:start + fields[6]]
        expected = {b"dev", b"proc", b"sys", b"dev/console", b"init", b"TRAILER!!!"}
        require(set(entries) == expected and not any(data[pos:]), "unexpected cpio layout")
        require(entries[b"dev/console"][0][9:11] == [5, 1], "wrong console")
        meta, init = entries[b"init"]
        require(meta[1] == 0o100755 and init[:6] == b"\x7fELF\x02\x01" and
                init[18:20] == b"\xb7\x00", "missing ARM64 init")
        for marker in (b"NXPE messages", b"NXPE USB retry", b"/dev/ttyGS0", b"SHLOG001"):
            require(marker in init, f"missing PE marker {marker!r}")
        return
    raise ValueError("no embedded PE initramfs")


def check(folder):
    img = (folder / "nx729j-pe.img").read_bytes()
    cfg = (folder / "pe.config").read_bytes()
    sums = (folder / "build.sha256").read_text().splitlines()
    for filename, blob in (("nx729j-pe.img", img), ("pe.config", cfg)):
        require(f"{hashlib.sha256(blob).hexdigest()}  {filename}" in sums, f"digest mismatch for {filename}")
    lines = cfg.decode().splitlines()
    for option in ("INITRAMFS_FORCE", "DEVTMPFS", "USB_CONFIGFS_ACM", "USB_DWC3", "USB_DWC3_GADGET", "SCSI_UFS_QCOM",
                   "BLK_DEV_SD", "EFI_PARTITION", "CMDLINE_FORCE", "NVMEM_REBOOT_MODE", "NVMEM_SPMI_SDAM",
                   "USB_DWC3_QCOM", "PHY_SNPS_EUSB2", "PHY_QCOM_EUSB2_REPEATER", "PHY_QCOM_QMP_COMBO",
                   "PHY_QCOM_QMP_UFS", "FB_SIMPLE"):
        require(f"CONFIG_{option}=y" in lines, f"missing built-in CONFIG_{option}")
    require("# CONFIG_USB_DWC3_DUAL_ROLE is not set" in lines,
            "PE must use DWC3 gadget-only mode")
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
    check_init(img)
    print(f"NX729J PE v4, {len(img)} bytes, DTB {length} bytes, SHA256 {hashlib.sha256(img).hexdigest()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    check(parser.parse_args().folder)
