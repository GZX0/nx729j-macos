#!/usr/bin/env python3
"""Inspect the actual NX729J v4 boot transport, compact Mu FV and packed FAT."""
import argparse
import hashlib
import lzma
from pathlib import Path
import struct
import uuid
import zlib

BOOT_LIMIT = 0x6000000
FD_SIZE = 0x300000
LZMA_SECTION = uuid.UUID("ee4e5898-3914-4259-9d6e-dc7bd79403cf").bytes_le
# FILE_GUID and EFI_FV_FILETYPE from the pinned UniXNUPkg and DarwinBoot INFs.
REQUIRED = {
    # The vendor PIL chain reads firmware partitions before displaying UniXNU.
    "UFSDxe": ("0d35cd8e-97ea-4f9a-96af-0f0d89f76567", 0x07),
    "UniXNU": ("9b665204-a133-47a2-9396-9e2b370a4e25", 0x09),
    "UniXNUDxe": ("29b950cf-586d-49ea-9d71-f88645ccdaf6", 0x07),
    "UniXNURamDiskDxe": ("75ca63ad-fbae-4a06-92a0-f937c671251d", 0x07),
    "DarwinBoot": ("1b64af87-8415-4b57-9b16-680d70913b9f", 0x07),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_fv(fd):
    # EFI_GUID_DEFINED_SECTION: 4-byte common header, GUID, DataOffset, Attributes.
    # SEC also carries the GUID as a constant in its decompression library.
    pos = fd.find(b"\x02" + LZMA_SECTION) + 1
    require(pos >= 4, "missing Mu guided LZMA section")
    size = int.from_bytes(fd[pos-4:pos-1], "little")
    offset = struct.unpack_from("<H", fd, pos + 16)[0]
    require(24 <= offset < size <= len(fd) - pos + 4, "bad guided section length")
    decoder = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE, memlimit=64 << 20)
    raw = decoder.decompress(fd[pos-4+offset:pos-4+size], max_length=16 << 20)
    require(decoder.eof, "incomplete compressed firmware volume")
    base = raw.find(b"_FVH") - 40
    require(base >= 0, "missing inner firmware volume")
    length, = struct.unpack_from("<Q", raw, base + 32)
    require(56 <= length <= len(raw) - base, "truncated inner firmware volume")
    fv = raw[base:base+length]
    header, = struct.unpack_from("<H", fv, 48)
    # ExtHeaderOffset follows the two-byte header checksum.
    ext = struct.unpack_from("<H", fv, 52)[0]
    if ext:
        header = max(header, ext + struct.unpack_from("<I", fv, ext + 16)[0])
    pos = (header + 7) & ~7
    files = {}
    while pos + 24 <= length and fv[pos:pos+24] != b"\xff" * 24:
        guid = str(uuid.UUID(bytes_le=fv[pos:pos+16]))
        size = int.from_bytes(fv[pos+20:pos+23], "little")
        require(24 <= size <= length - pos, f"invalid FFS length at {pos:#x}")
        if size > 24:
            files[guid] = fv[pos+18]
        pos += (size + 7) & ~7
    missing = [name for name, (guid, kind) in REQUIRED.items() if files.get(guid) != kind]
    require(not missing, "missing or mistyped FFS: " + ", ".join(missing))


def check_chunks(payload):
    magic, logical, chunk, count = struct.unpack_from("<8sQII", payload)
    require(magic == b"UNXNFAT1" and chunk == 1 << 20 and 0 < logical <= 1 << 30
            and logical % 512 == 0 and count == (logical + chunk - 1) // chunk,
            "invalid UNXNFAT1 geometry")
    end = 24 + 8 * count
    for i in range(count):
        off, size = struct.unpack_from("<II", payload, 24 + 8 * i)
        require(off >= end and size >= 8 and off + size <= len(payload), f"bad chunk {i}")
        compressed, decoded = struct.unpack_from("<II", payload, off)
        require(compressed + 8 == size and decoded == min(chunk, logical - i * chunk),
                f"invalid UEFI compression header in chunk {i}")
        end = off + size
    require((end + 4095) & ~4095 == len(payload), "BootShim mailbox size mismatch")
    return logical


def inspect(image):
    require(len(image) <= BOOT_LIMIT and image[:8] == b"ANDROID!", "oversize or invalid boot image")
    kernel, ramdisk = struct.unpack_from("<II", image, 8)
    require(struct.unpack_from("<I", image, 40)[0] == 4 and ramdisk == 0
            and 4096 + kernel <= len(image), "expected v4 with embedded payload")
    stream = zlib.decompressobj(31)
    arm = stream.decompress(image[4096:4096+kernel], 256 << 20)
    dtb = stream.unused_data
    require(stream.eof and dtb[:4] == b"\xd0\x0d\xfe\xed"
            and struct.unpack_from(">I", dtb, 4)[0] == len(dtb)
            and b"nubia,nx729j\0" in dtb, "missing NX729J DTB")
    require(arm[56:60] == b"ARM\x64" and struct.unpack_from("<QQ", arm, 8) ==
            (0xA7100000, len(arm)), "wrong ARM64 image geometry")
    # BootShim begins with ADR X1, _Payload. Decode its positive byte offset.
    adr, = struct.unpack_from("<I", arm)
    start = ((adr >> 29) & 3) | (((adr >> 5) & 0x7ffff) << 2)
    require(adr & 0x9f00001f == 0x10000001 and 64 <= start <= 4096,
            "unrecognized BootShim entry")
    end = start + FD_SIZE
    logical = check_chunks(arm[end:])
    check_fv(arm[start:end])
    return logical


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    try:
        require(args.image.stat().st_size <= BOOT_LIMIT, "image exceeds 96 MiB boot partition")
        data = args.image.read_bytes()
        logical = inspect(data)
    except (OSError, ValueError, struct.error, zlib.error, lzma.LZMAError) as error:
        parser.error(str(error))
    print(f"NX729J v4, {len(data)} bytes, FAT {logical} bytes, FV: {', '.join(REQUIRED)}")
    print("sha256", hashlib.sha256(data).hexdigest())
