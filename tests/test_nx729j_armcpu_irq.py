"""Exercise the NX729J GICD reader from the ArmCpu patch with a fake distributor."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "patches/nx729j-armcpu.patch"
CORE = Path(os.environ.get("UNIXNU_ROOT", ROOT.parent / "UniXNU"))
SOURCE = Path(os.environ.get("NX729J_ARMCPU_SOURCE", CORE / "drivers/ArmCpu/ArmCpu.cpp"))
if SOURCE.is_dir():
    SOURCE /= "ArmCpu.cpp"
if "NX729J_ARMCPU_SOURCE" not in os.environ and not SOURCE.is_file():
    SOURCE = ROOT.parent / "compare/armcpu.cpp"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


def reader():
    lines = PATCH.read_text(encoding="utf-8").splitlines()
    if lines[:2] != ["--- a/ArmCpu.cpp", "+++ b/ArmCpu.cpp"] or any(s.startswith("-") for s in lines[2:]):
        raise AssertionError("expected an insertion in ArmCpu.cpp only")
    return "".join(s[1:] + "\n" for s in lines[2:] if s.startswith("+")).encode()


class ArmCpuIrq(unittest.TestCase):
    @unittest.skipUnless(SOURCE.is_file() or "NX729J_ARMCPU_SOURCE" in os.environ,
                         "set NX729J_ARMCPU_SOURCE to ArmCpu.cpp at 13a27d44")
    def test_patch_round_trip(self):
        # Test an LF copy, never the checkout used to build a kernel.
        source = SOURCE.read_bytes().replace(b"\r\n", b"\n")
        self.assertEqual(hashlib.sha256(source).hexdigest(),
                         "8c8948b6ad0ba0281495d9217538e5893ac4a17aa52910a133b9b964127f2fec")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as work:
            local = Path(work) / "ArmCpu.cpp"
            local.write_bytes(source)
            subprocess.run(["git", "init", "-q"], cwd=work, check=True)

            def apply(*args):
                subprocess.run(["git", "-c", "core.autocrlf=false", "apply", *args, PATCH], cwd=work, check=True)

            apply("--check")
            apply()
            at = source.index(b"// One text row of the statistics")
            self.assertEqual(local.read_bytes(), source[:at] + reader() + source[at:])
            apply("-R", "--check")
            apply("-R")
            self.assertEqual(local.read_bytes(), source)

    @unittest.skipUnless(CXX, "requires a C++17 host compiler")
    def test_distributor(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as work:
            temp = Path(work)
            (temp / "Reader.inc").write_bytes(reader())
            exe = temp / ("irq.exe" if os.name == "nt" else "irq")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-O2", "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", work,
                            ROOT / "tests/nx729j_armcpu_irq.cpp", "-o", exe], cwd=work,
                           env=dict(os.environ, TMP=work, TEMP=work), check=True)
            subprocess.run([exe], cwd=work, timeout=15, check=True)
