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


def insertions():
    lines = PATCH.read_text(encoding="utf-8").splitlines()
    if lines[:2] != ["--- a/ArmCpu.cpp", "+++ b/ArmCpu.cpp"] or any(s.startswith("-") for s in lines[2:]):
        raise AssertionError("expected an insertion in ArmCpu.cpp only")
    chunks = []
    for line in lines[2:]:
        if line.startswith("@@ "):
            chunks.append(bytearray())
        elif line.startswith("+"):
            chunks[-1].extend((line[1:] + "\n").encode())
    return [bytes(chunk) for chunk in chunks]


def pinned():
    source = SOURCE.read_bytes().replace(b"\r\n", b"\n")
    if hashlib.sha256(source).hexdigest() != "8c8948b6ad0ba0281495d9217538e5893ac4a17aa52910a133b9b964127f2fec":
        raise AssertionError("expected ArmCpu.cpp at 13a27d44")
    return source


class ArmCpuIrq(unittest.TestCase):
    @unittest.skipUnless(SOURCE.is_file() or "NX729J_ARMCPU_SOURCE" in os.environ,
                         "set NX729J_ARMCPU_SOURCE to ArmCpu.cpp at 13a27d44")
    def test_patch_round_trip(self):
        # Test an LF copy, never the checkout used to build a kernel.
        source = pinned()
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as work:
            local = Path(work) / "ArmCpu.cpp"
            local.write_bytes(source)
            subprocess.run(["git", "init", "-q"], cwd=work, check=True)

            def apply(*args):
                subprocess.run(["git", "-c", "core.autocrlf=false", "apply", *args, PATCH], cwd=work, check=True)

            apply("--check")
            apply()
            original = local.read_bytes()
            for added in insertions():
                self.assertEqual(original.count(added), 1)
                original = original.replace(added, b"", 1)
            self.assertEqual(original, source)
            apply("-R", "--check")
            apply("-R")
            self.assertEqual(local.read_bytes(), source)

    @unittest.skipUnless(CXX, "requires a C++17 host compiler")
    def test_distributor(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as work:
            temp = Path(work)
            chunks = insertions()
            reader = b"".join(c for c in chunks if c.startswith(b"// NX729J "))
            # Use the real generic entry points whenever the pinned checkout
            # is available. The standalone distributor still runs in CI
            # without a local copy of the ArmCpu submodule.
            if SOURCE.is_file():
                local = temp / "ArmCpu.cpp"
                local.write_bytes(pinned())
                subprocess.run(["git", "init", "-q"], cwd=work, check=True)
                subprocess.run(["git", "-c", "core.autocrlf=false", "apply", PATCH], cwd=work, check=True)
                source = local.read_bytes()
                begin = source.index(b"static IOReturn spiAttachUnlocked")
                end = source.index(b'extern "C" uint64_t armcpu_spi_count', begin)
                generic = source[begin:end].replace(b'__asm__ volatile ("dsb sy" ::: "memory");',
                                                    b'__atomic_thread_fence (__ATOMIC_SEQ_CST);')
                (temp / "Generic.inc").write_bytes(generic)
                reader += b"#define NX_GENERIC_SPI_TEST 1\n"
            (temp / "Reader.inc").write_bytes(reader)
            exe = temp / ("irq.exe" if os.name == "nt" else "irq")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-O2", "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", work,
                            ROOT / "tests/nx729j_armcpu_irq.cpp", "-o", exe], cwd=work,
                           env=dict(os.environ, TMP=work, TEMP=work), check=True)
            subprocess.run([exe], cwd=work, timeout=15, check=True)
