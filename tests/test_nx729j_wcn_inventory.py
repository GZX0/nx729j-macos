"""Synthetic, trimmed FAT16 images. No external firmware or tools required."""
import hashlib
import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts/nx729j-wcn-inventory.py"
MODULE = runpy.run_path(str(SCRIPT))
SECTOR = 512
FAT = 17
ROOT = (1 + 2 * FAT) * SECTOR
DATA = ROOT + SECTOR
PATCH = b"\x01" + (600).to_bytes(3, "little") + b"P" * 600
NVM = b"\x02\x04\0\0test"


def entry(short, cluster, size=0, long=None):
    record = bytearray(32)
    assert len(short) == 11
    record[:11] = short
    record[11] = 32 if size else 16
    struct.pack_into("<HI", record, 26, cluster, size)
    if long:
        checksum = 0
        for byte in short:
            checksum = ((checksum >> 1) + ((checksum & 1) << 7) + byte) % 256
        name = (long + "\0").encode("utf-16le")
        for index in range(0, len(name), 26):
            part = name[index:index + 26].ljust(26, b"\xff")
            slot = bytearray(32)
            slot[0] = (index // 26 + 1) | (64 if index + 26 >= len(name) else 0)
            slot[11], slot[13] = 15, checksum
            slot[1:11], slot[14:26], slot[28:32] = part[:10], part[10:22], part[22:]
            record = slot + record
    return record


def fixture(bluetooth):
    image = bytearray(DATA + 8 * SECTOR)
    struct.pack_into("<HBHBHHBH", image, 11, SECTOR, 1, 1, 2, 16, 4200, 248, FAT)
    image[510:512] = b"\x55\xaa"
    image[ROOT:ROOT + 32] = entry(b"IMAGE      ", 2)

    def block(cluster, contents, following=0xffff):
        for start in (1, 1 + FAT):
            struct.pack_into("<H", image, start * SECTOR + 2 * cluster, following)
        start = DATA + (cluster - 2) * SECTOR
        image[start:start + len(contents)] = contents

    for start in (1, 1 + FAT):
        struct.pack_into("<HH", image, start * SECTOR, 0xfff8, 0xffff)
    ignored = (entry(b"PRIVATE BIN", 0, 5) + entry(b"WLAN_MACBIN", 0, 6)
               + entry(b"\xe5MTNV20 B21", 0, 7) + entry(b"HMTNV20 BIN", 0, 1, "other.bin"))
    if bluetooth:
        block(2, entry(b"HMTBTF~1TLV", 3, len(PATCH), "HMTBTFW20.tlv")
              + entry(b"HMTNV20 BIN", 4, len(NVM))
              + entry(b"HMTNV20 B14", 5, len(NVM))
              + entry(b"HMTNV2~1B10", 6, len(NVM), "hmtnv20.b104") + ignored)
        block(3, PATCH[:512], 9)
        block(9, PATCH[512:])
        block(4, NVM)
        block(5, NVM)
        block(6, NVM[:-1] + b"X")
    else:
        block(2, entry(b"KIWI       ", 3) + entry(b"AMSS    BIN", 0, 7))
        block(3, entry(b"PHY_UC~1ELF", 4, 6, "phy_ucode20.elf")
              + entry(b"BDWLAN  E01", 5, 3)
              + entry(b"BDWLAN  ELF", 6, 3) + ignored)
        block(4, b"secret")
        block(5, b"abc")
        block(6, b"xyz")
    return image


def invoke(*args):
    return subprocess.run([sys.executable, "-B", SCRIPT, *args], capture_output=True, timeout=10)


class WcnInventory(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.bt = Path(temp.name) / "private-bt.img"
        self.wifi = Path(temp.name) / "private-modem.img"
        self.bt.write_bytes(fixture(True))
        self.wifi.write_bytes(fixture(False))

    def test_aliases_and_fragmented_files(self):
        run = invoke(self.bt, self.wifi)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stderr, b"")
        self.assertEqual(self.bt.read_bytes(), fixture(True))
        self.assertEqual(self.wifi.read_bytes(), fixture(False))
        self.assertEqual(set(self.bt.parent.iterdir()), {self.bt, self.wifi})
        for word in (b"private", b"secret", b"wlan_mac", b"other.bin", b"test", b"amss"):
            self.assertNotIn(word, run.stdout.lower())
        report = json.loads(run.stdout)
        self.assertEqual(set(report), {"hmtbtfw", "hmtnv20", "phy_ucode", "bdwlan"})
        self.assertEqual(report["hmtbtfw"]["groups"], [
            {"aliases": ["hmtbtfw20.tlv"], "bytes": len(PATCH), "sha256": hashlib.sha256(PATCH).hexdigest()}])
        nvm = report["hmtnv20"]
        self.assertEqual((nvm["count"], nvm["unique"], nvm["variants"], nvm["unique_variants"]), (3, 2, 2, 2))
        self.assertIn({"aliases": ["hmtnv20.b14", "hmtnv20.bin"], "bytes": len(NVM),
                       "sha256": hashlib.sha256(NVM).hexdigest()}, nvm["groups"])
        self.assertEqual(report["phy_ucode"]["groups"][0]["aliases"], ["phy_ucode20.elf"])
        self.assertEqual(report["bdwlan"]["unique_variants"], 1)

    def test_reject_damaged_images(self):
        image = fixture(True)
        cases = [image[:-SECTOR], image[:-1], b"short", bytes(len(image))]
        for at in (510, 13, SECTOR + 8, DATA + 13, DATA + SECTOR, DATA + SECTOR + 1, DATA + SECTOR * 2):
            changed = image.copy()
            changed[at] ^= 1
            cases.append(changed)
        for cluster, following in ((3, 3), (3, 4), (3, 0xffff), (3, 0xfff7), (4, 9), (9, 0), (20, 0xffff)):
            changed = image.copy()
            for start in (1, 1 + FAT):
                struct.pack_into("<H", changed, start * SECTOR + cluster * 2, following)
            cases.append(changed)
        duplicate = image.copy()
        start = duplicate.index(b"HMTNV20 B14")
        duplicate[start:start + 11] = b"HMTNV20 BIN"
        cases.append(duplicate)
        for i, data in enumerate(cases):
            with self.subTest(i=i), self.assertRaises(ValueError):
                self.bt.write_bytes(data)
                MODULE["inventory"](self.bt, ("image",), MODULE["BT"])

    def test_cli_failure_is_redacted_and_atomic(self):
        self.wifi.write_bytes(b"private-marker")
        for args in ((self.bt, self.wifi), (self.bt,), (self.bt, "--private"), ("//private", self.wifi)):
            run = invoke(*args)
            self.assertEqual(run.returncode, 2)
            self.assertEqual(run.stdout, b"")
            self.assertNotIn(b"private", run.stderr.lower())


if __name__ == "__main__":
    unittest.main()
