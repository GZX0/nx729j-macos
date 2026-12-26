"""Build the single-port gadget against reviewed OnePlus headers when available."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
PIN = runpy.run_path(str(ROOT / "scripts/nx729j-acm.py"))
SOURCE = os.environ.get("NX729J_ACM_SOURCE")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class Serial(unittest.TestCase):
    def build(self, folder, gadget):
        exe = folder / ("serial.exe" if os.name == "nt" else "serial")
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                        "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder / "src",
                        "-I", ROOT / "package", f"-DWITH_GADGET={int(gadget)}",
                        ROOT / "tests/nx729j_usb_serial.cpp", "-o", exe], check=True, cwd=folder,
                       env=dict(os.environ, TMP=str(folder), TEMP=str(folder)))
        subprocess.run([exe], check=True, cwd=folder, timeout=15)

    def test_pipe(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            self.build(Path(tmp), False)

    @unittest.skipUnless(SOURCE, "set NX729J_ACM_SOURCE to the pinned Sm8750Dwc3 directory")
    def test_gadget(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            src = folder / "src"
            PIN["prepare"](Path(SOURCE), src)
            self.assertEqual(set(PIN["FILES"]), {p.name for p in src.iterdir()})
            with self.assertRaisesRegex(ValueError, "unreviewed"):
                PIN["prepare"](src, folder / "bad")
            self.assertFalse((folder / "bad").exists())
            with self.assertRaises(FileExistsError):
                PIN["prepare"](Path(SOURCE), src)
            self.build(folder, True)
