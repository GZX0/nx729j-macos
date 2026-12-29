"""Offline Hamilton selection. NX729J_BT_IMAGE optionally names a local A17 bluetooth.img."""
import ctypes as c
import hashlib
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
OK, INPUT, REPLY, CHIP, BOARD, READ, SIZE, TLV, DIGEST = range(9)
PATCH, NVM = 1, 2
READ_FAT = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint64, c.c_void_p, c.c_size_t)
SHA256 = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_size_t, c.c_void_p)


class Version(c.Structure):
    _fields_ = [("product", c.c_uint32), ("soc", c.c_uint32), ("rom", c.c_uint16), ("patch", c.c_uint16)]


class File(c.Structure):
    _fields_ = [("path", c.c_char * 24), ("bytes", c.c_uint32)]


def version_reply(product=0x19, soc=0x40170200, rom=0x0200):
    return b"\x00\x19\x0c" + struct.pack("<IHHI", product, 0x43fb, rom, soc)


def synthetic(alias, payload):
    # Small FAT16 fixture with a contiguous test file. Leave the free tail out.
    img = FAT["fixture"](True)[:FAT["DATA"] + 512]
    entry = FAT["entry"](b"TESTFI~1BIN", 3, len(payload), alias)
    img[FAT["DATA"]:] = entry.ljust(512, b"\0")
    for index in range(0, len(payload), 512):
        cluster = 3 + index // 512
        for start in (1, 1 + FAT["FAT"]):
            nxt = cluster + 1 if index + 512 < len(payload) else 0xffff
            struct.pack_into("<H", img, start * 512 + cluster * 2, nxt)
        img.extend(payload[index:index + 512].ljust(512, b"\0"))
    return bytes(img)


@unittest.skipUnless(CC, "requires a C11 compiler")
class BtFirmware(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None)
        cls.addClassCleanup(folder.cleanup)
        compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
        lib = Path(folder.name) / ("nxbt.dll" if os.name == "nt" else "nxbt.so")
        options = ["-dynamiclib"] if sys.platform == "darwin" else ["-shared"]
        options += ["-Wl,--export-all-symbols"] if os.name == "nt" else ["-fPIC"]
        subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", *options,
                        "-I", ROOT / "package", ROOT / "package/FatVolume.c", ROOT / "package/NxBtFirmware.c",
                        ROOT / "tests/nx729j_bt_host.c", "-o", lib], cwd=folder.name, check=True,
                       env=dict(os.environ, TMP=folder.name, TEMP=folder.name))
        cls.api = api = c.CDLL(str(lib))
        if os.name == "nt":
            import _ctypes
            cls.addClassCleanup(_ctypes.FreeLibrary, api._handle)
        api.nx_bt_version.argtypes = [c.c_char_p, c.c_size_t, c.POINTER(Version)]
        api.nx_bt_board.argtypes = [c.c_char_p, c.c_size_t, c.POINTER(c.c_uint16)]
        api.nx_bt_select.argtypes = [c.POINTER(Version), c.c_int, c.c_uint16, c.POINTER(File)]
        api.nx_bt_host_read.argtypes = [READ_FAT, c.c_uint64, c.POINTER(Version), c.c_int, c.c_uint16,
                                         SHA256, c.c_void_p, c.c_size_t, c.POINTER(c.c_size_t)]
        api.nx_bt_host_inventory.argtypes = [READ_FAT, c.c_uint64, SHA256, c.c_void_p, c.c_size_t,
                                             c.POINTER(c.c_uint)]

    def parse(self, reply, expected=OK):
        v = Version(1, 2, 3, 4)
        self.assertEqual(self.api.nx_bt_version(reply, len(reply), v), expected)
        if expected != OK:
            self.assertEqual(bytes(v), bytes(Version()))
        return v

    def board(self, reply, expected=OK):
        out = c.c_uint16(0xaaaa)
        self.assertEqual(self.api.nx_bt_board(reply, len(reply), out), expected)
        if expected != OK:
            self.assertEqual(out.value, 0)
        return out.value

    def choose(self, version, part, board, expected=OK):
        result = File(b"old", 1234)
        self.assertEqual(self.api.nx_bt_select(version, part, board, result), expected)
        if expected != OK:
            self.assertEqual((result.path, result.bytes), (b"", 0))
        return result

    def test_hci_and_two_stage_selection(self):
        version = self.parse(version_reply())
        self.assertEqual((version.product, version.soc, version.rom, version.patch),
                         (0x19, 0x40170200, 0x0200, 0x43fb))
        self.assertEqual(self.choose(version, PATCH, 0).path, b"image/hmtbtfw20.tlv")
        self.choose(version, PATCH, 0x14, INPUT)
        self.choose(version, NVM, 0, BOARD)
        self.choose(version, 3, 0x14, INPUT)
        for bid in (0x14, 0x1e, 0x104, 0x113):
            got = self.board(b"\0\x23\x02" + struct.pack(">H", bid))
            self.assertEqual(got, bid)
            self.assertEqual(self.choose(version, NVM, got).path, f"image/hmtnv20.b{bid:02x}".encode())
        for bid in (0xffff, 0x15, 0x04, 0x114, 0x1234, 0x1014):
            self.choose(version, NVM, bid, BOARD)
        for changed in (version_reply(product=0x10019), version_reply(soc=0x40210200),
                        version_reply(rom=0x0210), version_reply(rom=0x0100)):
            self.choose(self.parse(changed), PATCH, 0, CHIP)
            self.choose(self.parse(changed), NVM, 0x14, CHIP)

    def test_malformed_replies(self):
        valid = version_reply()
        for reply in (b"", valid[1:], valid + b"!", b"\x01" + valid[1:], b"\0\x23" + valid[2:],
                      version_reply(soc=0), version_reply(product=0), version_reply(rom=0)):
            self.parse(reply, REPLY)
        for reply in (b"", valid, b"\0\x23\0\x14", b"\1\x23\0\0\x14", b"\0\x19\0\0\x14"):
            self.board(reply, REPLY)
        for reply in (b"\0\x23\0\0\0", b"\0\x23\0\xff\xff"):
            self.board(reply, BOARD)

    def verify(self, image, part, board, expected, capacity=220428, inventory=None, fail_hash=0):
        reads = 0
        @READ_FAT
        def read(_, at, out, size):
            nonlocal reads
            reads += 1
            if at + size > len(image):
                return -1
            c.memmove(out, image[at:at + size], size)
            return 0

        calls = 0
        @SHA256
        def sha256(data, size, digest):
            nonlocal calls
            calls += 1
            if calls == fail_hash:
                return -1
            c.memmove(digest, hashlib.sha256(c.string_at(data, size)).digest(), 32)
            return 0

        # Mount the declared partition. The callback rejects all missing bytes.
        sectors = struct.unpack_from("<H", image, 19)[0] or struct.unpack_from("<I", image, 32)[0]
        partition = sectors * struct.unpack_from("<H", image, 11)[0]
        version = self.parse(version_reply())
        verified = c.c_size_t(999)
        scratch = c.create_string_buffer(capacity)
        if inventory is not None:
            count = c.c_uint(999)
            self.assertEqual(self.api.nx_bt_host_inventory(read, partition, sha256, scratch, capacity, count),
                             expected)
            self.assertEqual(count.value, inventory)
            self.assertEqual(calls, fail_hash or inventory)
            self.assertLessEqual(reads, 2048)
            return
        self.assertEqual(self.api.nx_bt_host_read(read, partition, version, part, board, sha256,
                                                   scratch, capacity, verified), expected)
        self.assertEqual(verified.value, self.choose(version, part, board).bytes if expected == OK else 0)

    def test_no_fallback_and_invalid_contents(self):
        data = bytearray(9084)
        struct.pack_into("<I", data, 0, 9080 << 8 | 2)
        for name in ("hmtnv20.bin", "hmtnv20.b1e", "hmtnv20.b114"):
            self.verify(synthetic(name, data), NVM, 0x14, READ)
        self.verify(synthetic("hmtnv20.b14", data[:-1]), NVM, 0x14, SIZE)
        self.verify(synthetic("hmtnv20.b14", data), NVM, 0x14, SIZE, capacity=9083)
        self.verify(synthetic("hmtnv20.b14", data), NVM, 0x14, TLV)
        self.verify(synthetic("hmtnv20.b14", data), None, None, READ, inventory=0)
        for offset, tag, length in ((4, 2, 6), (22, 17, 3), (37, 27, len(data) - 49)):
            struct.pack_into("<HH", data, offset, tag, length)
        self.verify(synthetic("hmtnv20.b14", data), NVM, 0x14, DIGEST)
        for offset, val in ((0, 4), (1, 0), (6, 5), (22, 2), (24, 2), (39, 255)):
            changed = data.copy()
            changed[offset] = val
            self.verify(synthetic("hmtnv20.b14", changed), NVM, 0x14, TLV)
        patch = bytearray(220428)
        struct.pack_into("<IIIBBBxHHH", patch, 0, (len(patch) - 4) << 8 | 1, len(patch) - 36,
                         len(patch) - 72, 1, 0, 3, 0x19, 0x0200, 0x587b)
        self.verify(synthetic("hmtbtfw20.tlv", patch), PATCH, 0, DIGEST)
        for offset in (0, 1, 4, 8, 14, 16, 18, 20):
            changed = patch.copy()
            changed[offset] ^= 1
            self.verify(synthetic("hmtbtfw20.tlv", changed), PATCH, 0, TLV)

    @unittest.skipUnless(os.environ.get("NX729J_BT_IMAGE"), "optional local A17 image")
    def test_local_a17(self):
        source = os.environ["NX729J_BT_IMAGE"]
        manifest = INV["inventory"](source, ("image",), INV["BT"])
        path = Path(source)
        self.assertLessEqual(path.stat().st_size, 128 << 20)
        image = path.read_bytes()
        self.verify(image, None, None, OK, inventory=46)
        self.verify(image, None, None, SIZE, capacity=220427, inventory=0)
        for failure in (1, 3, 46):
            self.verify(image, None, None, DIGEST, inventory=failure - 1, fail_hash=failure)
        self.verify(image, PATCH, 0, OK)
        ids = {int(alias.split(".b")[1], 16) for row in manifest["hmtnv20"]["groups"]
               for alias in row["aliases"] if not alias.endswith(".bin")}
        self.assertEqual(len(ids), 45)
        for bid in sorted(ids):
            with self.subTest(board=bid):
                self.verify(image, NVM, bid, OK)
        version = self.parse(version_reply())
        for bid in range(65536):
            self.choose(version, NVM, bid, OK if bid in ids else BOARD)


if __name__ == "__main__":
    unittest.main()
