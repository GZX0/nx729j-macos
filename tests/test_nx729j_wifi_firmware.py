"""Offline Kiwi tests. NX729J_WIFI_IMAGE optionally names a local A17 modem.img."""
import ctypes as c
import hashlib
import io
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")
INV = runpy.run_path(str(ROOT / "scripts/nx729j-wcn-inventory.py"))
FAT = runpy.run_path(str(ROOT / "tests/test_nx729j_wcn_inventory.py"))
OK, INPUT, REPLY, CHIP, BOARD, READ, SIZE, ELF, DIGEST = range(9)
AMSS, REGDB, BDF, PHY = 1, 2, 3, 4
PCI, TCSR = 0x110717cb, 0x40170200
READ_FAT = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint64, c.c_void_p, c.c_size_t)
SHA256 = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_size_t, c.c_void_p)


class Caps(c.Structure):
    _fields_ = [(field, c.c_uint32) for field in ("chip", "family", "board", "soc")]


class File(c.Structure):
    _fields_ = [("path", c.c_char * 32), ("bytes", c.c_uint32)]


def message(board=1, chip=2, family=4, soc=0x40170200, status=0, drop=None, extra=b""):
    tlvs = {0x11: (board,), 0x02: (status,), 0x10: (chip, family), 0x12: (soc,)}
    body = b"".join(struct.pack("<BH" + "I" * len(fields), tag, 4 * len(fields), *fields)
                    for tag, fields in tlvs.items() if tag != drop) + extra
    return struct.pack("<BHHH", 2, 0x1234, 0x24, len(body)) + body


def synthetic(name, data):
    # Build a single file under image/kiwi in the synthetic FAT16 volume.
    img = FAT["fixture"](False)[:FAT["DATA"] + 2 * 512]
    entry = FAT["entry"](b"TESTFI~1BIN", 4, len(data), name)
    img[FAT["DATA"] + 512:] = entry.ljust(512, b"\0")
    for offset in range(0, len(data), 512):
        cluster = 4 + offset // 512
        nxt = cluster + 1 if offset + 512 < len(data) else 0xffff
        for start in (1, 1 + FAT["FAT"]):
            struct.pack_into("<H", img, 512 * start + 2 * cluster, nxt)
        img.extend(data[offset:offset + 512].ljust(512, b"\0"))
    img.extend(bytes(4200 * 512 - len(img)))
    return io.BytesIO(img)


@unittest.skipUnless(CC, "requires a C11 compiler")
class WifiFirmware(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None)
        cls.addClassCleanup(folder.cleanup)
        compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
        lib = Path(folder.name) / ("nxwifi.dll" if os.name == "nt" else "nxwifi.so")
        options = ["-dynamiclib"] if sys.platform == "darwin" else ["-shared"]
        options += ["-Wl,--export-all-symbols"] if os.name == "nt" else ["-fPIC"]
        subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", *options,
                        "-I", ROOT / "package", ROOT / "package/FatVolume.c", ROOT / "package/NxWifiFirmware.c",
                        ROOT / "tests/nx729j_wifi_firmware_host.c", "-o", lib], cwd=folder.name, check=True,
                       env=dict(os.environ, TMP=folder.name, TEMP=folder.name))
        cls.api = api = c.CDLL(str(lib))
        if os.name == "nt":
            import _ctypes
            cls.addClassCleanup(_ctypes.FreeLibrary, api._handle)
        select = [c.c_uint32, c.c_uint32, c.POINTER(Caps), c.c_int]
        api.nx_wifi_caps.argtypes = [c.c_char_p, c.c_size_t, c.c_uint16, c.POINTER(Caps)]
        api.nx_wifi_select.argtypes = [*select, c.POINTER(File)]
        api.nx_wifi_host_read.argtypes = [READ_FAT, c.c_uint64, *select, SHA256, c.c_void_p,
                                           c.c_size_t, c.POINTER(c.c_size_t)]

    def parse(self, reply, expected=OK):
        out = Caps(1, 2, 3, 4)
        self.assertEqual(self.api.nx_wifi_caps(reply, len(reply), 0x1234, out), expected)
        if expected != OK:
            self.assertEqual(bytes(out), bytes(Caps()))
        return out

    def choose(self, part, caps, expected=OK, pci=PCI, tcsr=TCSR):
        out = File(b"old", 1234)
        self.assertEqual(self.api.nx_wifi_select(pci, tcsr, caps, part, out), expected)
        if expected != OK:
            self.assertEqual((out.path, out.bytes), (b"", 0))
        return out

    def test_mission_mode_and_board_suffix(self):
        self.assertEqual(self.choose(AMSS, None).path, b"image/kiwi/amss20.bin")
        caps = self.parse(message(board=0x0e, extra=b"\x14\x03\0abc"))
        self.assertEqual((caps.chip, caps.family, caps.board, caps.soc), (2, 4, 14, 0x40170200))
        self.assertEqual(self.choose(BDF, caps).path, b"image/kiwi/bdwlan.e0e")
        self.assertEqual(self.choose(REGDB, caps).path, b"image/kiwi/regdb.bin")
        self.assertEqual(self.choose(PHY, caps).path, b"image/kiwi/phy_ucode20.elf")
        self.choose(AMSS, caps, INPUT)
        self.choose(5, caps, INPUT)
        for pci, tcsr in ((0x110317cb, TCSR), (0x11071234, TCSR), (PCI, 0), (PCI, 0x40170100)):
            self.choose(AMSS, None, CHIP, pci, tcsr)
            self.choose(BDF, caps, CHIP, pci, tcsr)
        for part in (BDF, REGDB, PHY):
            self.choose(part, None, INPUT)
            for raw in (message(chip=0x12), message(family=5), message(soc=0x40210200)):
                self.choose(part, self.parse(raw), CHIP)
            for bid in (0, 5, 6, 0x37, 0xfe, 0x101, 0x1ff, 0x10001, 0xffffffff):
                self.choose(part, self.parse(message(board=bid)), BOARD)

    def test_default_board_selection(self):
        caps = Caps(2, 4, 0xff, TCSR)
        file = self.choose(BDF, caps)
        self.assertEqual((file.path, file.bytes), (b"image/kiwi/bdwlan.elf", 88704))
        self.assertEqual(self.choose(REGDB, caps).path, b"image/kiwi/regdb.bin")
        self.assertEqual(self.choose(PHY, caps).path, b"image/kiwi/phy_ucode20.elf")
        self.choose(BDF, Caps(0x12, 4, 0xff, TCSR), CHIP)
        self.verify(synthetic("bdwlan.e01", bytes(88792)), BDF, caps, READ)
        self.verify(synthetic("bdwlan.elf", bytes(88792)), BDF, caps, SIZE)

    def test_malformed_qmi(self):
        raw = message()
        for n in range(len(raw)):
            self.parse(raw[:n], REPLY)
        for i in (0, 1, 3, 5, 8):
            changed = bytearray(raw)
            changed[i] ^= 1
            self.parse(bytes(changed), REPLY)
        for tag in (2, 0x10, 0x11, 0x12):
            if tag != 0x11:
                self.parse(message(drop=tag), REPLY)
            self.parse(message(extra=bytes([tag, 4, 0, 1, 0, 0, 0])), REPLY)
        for reply in (message(status=1), message(status=0x10001), message(extra=b"\x03\x00\x00"),
                      message(extra=b"\x14\x08"),
                      message(extra=b"\x14\xff\xff"), raw + b"!"):
            self.parse(reply, REPLY)

    def test_kiwi_capability_envelope(self):
        # Match the observed length, without assuming any unobserved payload.
        partial = message(drop=0x11, status=0x10000)
        extra = bytes(686 - len(partial) - 3)
        raw = message(drop=0x11, status=0x10000, extra=struct.pack("<BH", 0x37, len(extra)) + extra)
        self.assertEqual(len(raw), 686)
        self.assertEqual(self.parse(raw).board, 0xff)
        self.assertEqual(self.choose(BDF, self.parse(raw)).path, b"image/kiwi/bdwlan.elf")
        self.parse(raw[:-1], REPLY)
        fields = (c.c_uint * 4)()
        check = self.api.nx_wifi_cap_fields
        check.argtypes = [c.c_char_p, c.c_size_t, c.c_uint, c.POINTER(c.c_uint)]
        self.assertEqual(check(raw, len(raw), 0x1234, fields), 5)
        self.assertEqual(list(fields), [2, 4, 255, TCSR])
        for txn in (0x1235, 0x11234):
            self.assertEqual(check(raw, len(raw), txn, fields), -1)
        for tag, mask in ((0x10, 6), (0x12, 3), (None, 7), (2, -1)):
            data = message(drop=tag)
            self.assertEqual(check(data, len(data), 0x1234, fields), mask)

    def verify(self, source, part, caps, expected, capacity=None):
        @READ_FAT
        def read(_, at, out, size):
            source.seek(at)
            data = source.read(size)
            if len(data) != size:
                return -1
            c.memmove(out, data, size)
            return 0

        @SHA256
        def sha256(data, size, digest):
            c.memmove(digest, hashlib.sha256(c.string_at(data, size)).digest(), 32)
            return 0

        size = self.choose(part, caps).bytes
        verified = c.c_size_t(999)
        scratch = c.create_string_buffer(size if capacity is None else capacity)
        self.assertEqual(self.api.nx_wifi_host_read(read, source.seek(0, 2), PCI, TCSR, caps, part,
                                                     sha256, scratch, len(scratch), verified), expected)
        self.assertEqual(verified.value, size if expected == OK else 0)

    def test_no_fallback_or_malformed_elf(self):
        caps = self.parse(message())
        data = bytearray(88792)
        for name in ("bdwlan.elf", "bdwlan.e02", "board.bin", "board-2.bin", "bdwlang.e01"):
            self.verify(synthetic(name, data), BDF, caps, READ)
        self.verify(synthetic("bdwlan.e01", data[:-1]), BDF, caps, SIZE)
        self.verify(synthetic("bdwlan.e01", data), BDF, caps, SIZE, capacity=88791)
        self.verify(synthetic("bdwlan.e01", data), BDF, caps, ELF)
        struct.pack_into("<7s9xHHIIIIIHHH", data, 0, b"\x7fELF\x01\x01\x01", 2, 40, 1, 0, 52, 0, 0, 52, 32, 1)
        struct.pack_into("<IIIIII", data, 52, 1, 1024, 0, 0, 87040, 87040)
        self.verify(synthetic("bdwlan.e01", data), BDF, caps, DIGEST)
        for offset in (0, 4, 18, 28, 44, 52, 56, 68, 72):
            changed = data.copy()
            changed[offset:offset + 4] = b"\xff" * 4 if offset != 72 else bytes(4)
            self.verify(synthetic("bdwlan.e01", changed), BDF, caps, ELF)

    @unittest.skipUnless(os.environ.get("NX729J_WIFI_IMAGE"), "optional local A17 image")
    def test_local_a17(self):
        source = os.environ["NX729J_WIFI_IMAGE"]
        manifest = INV["inventory"](source, ("image", "kiwi"), INV["WIFI"])
        ids = {int(name.split(".e")[1], 16) for row in manifest["bdwlan"]["groups"]
               for name in row["aliases"] if not name.endswith(".elf")}
        self.assertEqual(len(ids), 54)
        with Path(source).open("rb") as stream:
            self.verify(stream, AMSS, None, OK)
            for part in (REGDB, PHY):
                self.verify(stream, part, self.parse(message()), OK)
            for bid in range(256):
                caps = self.parse(message(board=bid))
                if bid == 0xff:
                    self.verify(stream, BDF, caps, OK)
                elif bid in ids:
                    with self.subTest(board=bid):
                        self.assertEqual(self.choose(BDF, caps).path, f"image/kiwi/bdwlan.e{bid:02x}".encode())
                        self.verify(stream, BDF, caps, OK)
                else:
                    self.choose(BDF, caps, BOARD)


if __name__ == "__main__":
    unittest.main()
