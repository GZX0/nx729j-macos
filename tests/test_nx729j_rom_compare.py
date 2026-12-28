"""Exercise the read-only ROM comparison using synthetic FAT16 packages."""
import copy
import hashlib
import json
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts/nx729j-rom-compare.py"
ROM = runpy.run_path(str(SCRIPT))
FAT = runpy.run_path(str(Path(__file__).with_name("test_nx729j_wcn_inventory.py")))


def modem():
    image = FAT["fixture"](False)
    sector = FAT["SECTOR"]
    data = FAT["DATA"]
    # Append ADSP and DTB alongside image/kiwi in the existing test volume.
    entries = FAT["entry"](b"ADSP    MDT", 7, 4) + FAT["entry"](b"ADSP    B01", 8, 4)
    entries += FAT["entry"](b"ADSP_DTBMDT", 9, 4)
    image[data + 64:data + 64 + len(entries)] = entries
    for cluster, payload in enumerate((b"meta", b"code", b"tree"), 7):
        for start in (1, 1 + FAT["FAT"]):
            struct.pack_into("<H", image, start * sector + 2 * cluster, 0xffff)
        offset = data + (cluster - 2) * sector
        image[offset:offset + 4] = payload
    return image


def invoke(*args):
    return subprocess.run([sys.executable, "-B", SCRIPT, *args], capture_output=True, timeout=10)


class RomCompare(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.left = Path(temp.name) / "private-left" / "images"
        self.right = Path(temp.name) / "private-right" / "images"
        for directory in (self.left, self.right):
            directory.mkdir(parents=True)
            (directory / "modem.img").write_bytes(modem())
            (directory / "bluetooth.img").write_bytes(FAT["fixture"](True))
            (directory / "userdata.img").mkdir()  # Opening this would fail.

    def test_equal_and_read_only(self):
        run = invoke(self.left.parent, self.right)
        self.assertEqual(run.returncode, 0, run.stderr)
        report = json.loads(run.stdout)
        self.assertEqual({key: value["counts"] for key, value in report.items()}, {
            "images": {"same": 2}, "kiwi": {"same": 3}, "hmt": {"same": 4},
            "adsp": {"same": 2}, "adsp_dtb": {"same": 1},
        })
        self.assertEqual(report["adsp"]["files"]["adsp.b01"]["left"],
                         {"bytes": 4, "sha256": hashlib.sha256(b"code").hexdigest()})
        for word in (b"private", b"secret", b"userdata", b"wlan_mac", b"other.bin"):
            self.assertNotIn(word, run.stdout.lower())
        for directory in (self.left, self.right):
            self.assertEqual((directory / "modem.img").read_bytes(), modem())
            self.assertEqual((directory / "bluetooth.img").read_bytes(), FAT["fixture"](True))
            self.assertEqual(len(list(directory.iterdir())), 3)

    def test_aliases_and_image_changes(self):
        (self.right / "modem.img").write_bytes(modem().replace(b"code\0", b"edit\0"))
        bt = FAT["fixture"](True).replace(b"HMTNV20 B14", b"HMTNV20 B15")
        (self.right / "bluetooth.img").write_bytes(bt)
        (self.right / "boot.img").write_bytes(b"new")
        run = invoke(self.left, self.right.parent)
        self.assertEqual(run.returncode, 0, run.stderr)
        report = json.loads(run.stdout)
        self.assertEqual(report["images"]["counts"], {"changed": 2, "added": 1})
        self.assertEqual(report["adsp"]["files"]["adsp.b01"]["status"], "changed")
        self.assertEqual(report["kiwi"]["counts"], {"same": 3})
        self.assertEqual(report["hmt"]["files"]["hmtnv20.b14"]["status"], "removed")
        self.assertEqual(report["hmt"]["files"]["hmtnv20.b15"]["status"], "added")
        self.assertIsNone(report["hmt"]["files"]["hmtnv20.b15"]["left"])

    def test_snapshot_replaces_old_directory(self):
        (self.left / "boot.img").write_bytes(b"old")
        (self.right / "dtbo.img").write_bytes(b"new")
        (self.right / "modem.img").write_bytes(modem().replace(b"code\0", b"edit\0"))
        (self.right / "bluetooth.img").write_bytes(
            FAT["fixture"](True).replace(b"HMTNV20 B14", b"HMTNV20 B15"))
        direct = invoke(self.left, self.right.parent)
        self.assertEqual(direct.returncode, 0, direct.stderr)
        run = invoke("--snapshot", self.left.parent)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stderr, b"")
        self.assertEqual(run.stdout, invoke("--snapshot", self.left).stdout)
        data = json.loads(run.stdout)
        self.assertEqual(set(data), {"images", "hmt", "kiwi", "adsp", "adsp_dtb"})
        self.assertEqual(set(data["images"]), {"modem.img", "bluetooth.img", "boot.img"})
        self.assertEqual(data["images"]["boot.img"], {
            "bytes": 3, "sha256": hashlib.sha256(b"old").hexdigest()})
        for word in (b"private", b"secret", b"userdata", b"wlan_mac", b"other.bin"):
            self.assertNotIn(word, run.stdout.lower())
        self.assertEqual(len(list(self.left.iterdir())), 4)
        baseline = self.left.parent / "private-baseline.json"
        self.left.rename(self.left.with_name("unavailable"))
        for encoding in ("utf-8", "utf-16"):
            with self.subTest(encoding=encoding):
                raw = run.stdout.decode().encode(encoding)
                baseline.write_bytes(raw)
                saved = invoke("--baseline", baseline, self.right)
                self.assertEqual(saved.returncode, 0, saved.stderr)
                self.assertEqual(saved.stdout, direct.stdout)
                self.assertEqual(baseline.read_bytes(), raw)

    def test_baseline_whitelist_and_sizes(self):
        data = ROM["snapshot"](self.left)
        self.assertEqual(ROM["validate_snapshot"](data), data)
        key = "hmtnv20.b14"
        for size in (True, False, 0, -1, 1.0, "1", None, 1 << 63):
            candidate = copy.deepcopy(data)
            candidate["images"]["modem.img"]["bytes"] = size
            with self.subTest(size=size), self.assertRaises(ValueError):
                ROM["validate_snapshot"](candidate)
        for digest in ("a" * 63, "a" * 65, "G" * 64, "A" * 64, "a" * 64 + "\n", 0, None, []):
            candidate = copy.deepcopy(data)
            candidate["hmt"][key]["sha256"] = digest
            with self.subTest(digest=digest), self.assertRaises(ValueError):
                ROM["validate_snapshot"](candidate)
        for family, filename in (("images", "userdata.img"), ("images", "boot.img/.."),
                                 ("kiwi", "hmtnv20.b14"), ("hmt", "hmtnv20.b1234"),
                                 ("hmt", "../secret"), ("hmt", "HMTNV20.B14"),
                                 ("adsp", "adsp_dtb.mdt"), ("adsp_dtb", "adsp.mdt")):
            candidate = copy.deepcopy(data)
            candidate[family][filename] = data["hmt"][key]
            with self.subTest(filename=filename), self.assertRaises(ValueError):
                ROM["validate_snapshot"](candidate)
        for change in (
            lambda d: d.update(private="private"),
            lambda d: d.pop("hmt"),
            lambda d: d.update(kiwi=[]),
            lambda d: d["images"].pop("bluetooth.img"),
            lambda d: d["images"]["modem.img"].update(bytes=513),
            lambda d: d["hmt"].clear(),
            lambda d: d["hmt"][key].update(bytes=4),
            lambda d: d["hmt"][key].update(bytes=(16 << 20) + 1),
            lambda d: d["hmt"][key].update(private="private"),
            lambda d: d["hmt"][key].pop("bytes"),
            lambda d: d["hmt"].update({key: "private"}),
        ):
            candidate = copy.deepcopy(data)
            change(candidate)
            with self.assertRaises(ValueError):
                ROM["validate_snapshot"](candidate)

    def test_baseline_redacts_errors_and_duplicate_fields(self):
        baseline = self.left.parent / "private-baseline.json"
        good = invoke("--snapshot", self.left).stdout
        payloads = (
            b"private-marker", b"\xff\xff", b"[]", b"[" * 3000 + b"]" * 3000,
            good.replace(b'"bytes":', b'"bytes": 1, "bytes":', 1),
            good.replace(b'"sha256":', b'"sha256": "secret", "sha256":', 1),
            good.replace(b'"adsp":', b'"adsp": {}, "adsp":', 1),
            good.replace(b"adsp.b01", b"private-marker"),
            good.replace(b'"bytes":', b'"secret": "secret", "bytes":', 1),
            good.replace(b'"bytes": 4', b'"bytes": NaN', 1),
            good + b" " * ROM["MAX_BASELINE_BYTES"],
        )
        for raw in payloads:
            self.assertNotEqual(raw, good)
            baseline.write_bytes(raw)
            run = invoke("--baseline", baseline, self.right)
            self.assertEqual(run.returncode, 2)
            self.assertEqual(run.stdout, b"")
            for word in (b"private", b"secret", b"traceback"):
                self.assertNotIn(word, run.stderr.lower())

    def test_malformed_or_missing_package_redacts_errors(self):
        (self.right / "modem.img").write_bytes(b"private-marker")
        for args in ((self.left, self.right), (self.left,), ("//private", self.right),
                     (self.left, self.right / "private"), ("--snapshot", self.right),
                     ("--snapshot",), ("--baseline",), ("--baseline", self.left),
                     ("--baseline", self.left, self.right), ("--baseline", "//private", self.right)):
            run = invoke(*args)
            self.assertEqual(run.returncode, 2)
            self.assertEqual(run.stdout, b"")
            self.assertNotIn(b"private", run.stderr.lower())


if __name__ == "__main__":
    unittest.main()
