"""Host checks for the NX729J menu and persistent Data boundary. No device I/O."""
from pathlib import Path
import runpy
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[1]
storage = runpy.run_path(str(ROOT / "scripts/check-nx729j-storage.py"))


def board():
    return tomllib.loads((ROOT / "board.toml").read_text())


class Geometry(unittest.TestCase):
    def test_header_bitmap_and_guard(self):
        spec = board()
        size = 192 * 2**30 + (1 + 1536) * 4096
        self.assertEqual(storage["store_bytes"](192), size)
        total = storage["root_size"]() + 1024 * 4096 + size + 2**30
        partition = spec["userdata"]
        partition["last_lba"] = partition["first_lba"] + total // 4096 - 1
        self.assertEqual(storage["layout"](spec, 192)[2], 0)
        partition["last_lba"] -= 1
        with self.assertRaisesRegex(ValueError, "4096 bytes"):
            storage["layout"](spec, 192)


class Menus(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tools = runpy.run_path(str(ROOT / "scripts/nx729j-ufs-report.py"))
        payload = board()["os_overrides"][storage["PROFILE"]]["payload"]
        cls.raw = ('''[[entry]]
id = "xnu"
title = "macOS 27.3 - UFS"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "''' + " ".join(payload["kernel_args"]) + '"').encode().ljust(2552)

    def entries(self, builder):
        result = self.tools[builder](self.raw, None, False, False)
        self.assertEqual(len(result), len(self.raw))
        config = tomllib.loads(result.decode())
        self.assertEqual(config["boot"], dict(timeout=-1, default="shutdown", fallback_timeout=120))
        self.assertEqual(config["entry"][-1]["action"], "shutdown")
        self.assertNotIn(b"data-reset", result)
        return [set(e["args"].split()) for e in config["entry"][:-1]]

    def test_reports(self):
        entries = self.entries("menu")
        for args, level in zip(entries, (11, 12, 7), strict=True):
            self.assertTrue({"log=0", "data-persist=0", f"native-ufs-probe={level}"} <= args)

    def test_console(self):
        normal, early, late = self.entries("console_menu")
        self.assertFalse(any(a.startswith("native-ufs-probe") for a in normal))
        self.assertTrue({"smp=0", "usb=0", "data-persist=2", "apfs-boot-shim=1"} <= normal)
        for args in (normal, early, late):
            self.assertTrue({"vc-text=1", "native-ufs-wb=0", "native-ufs-coherent=0",
                             "board-clock=0", "log=0"} <= args)
        for args, delay in ((early, 3), (late, 12)):
            self.assertTrue({"data-persist=0", "native-ufs-probe=13",
                             f"native-ufs-stats-delay={delay}"} <= args)

    def test_short_fat_extent(self):
        with self.assertRaisesRegex(ValueError, "menu needs"):
            self.tools["console_menu"](self.raw.rstrip(), None, False, False)


if __name__ == "__main__":
    unittest.main()
