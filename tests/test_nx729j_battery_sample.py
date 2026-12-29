"""NX729J charger domain and PMIC readiness, with only memory-backed transports."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for battery tests")
class BatterySample(unittest.TestCase):
    def test_probe_registration(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            temp = Path(folder)
            for header in ("IOKit/IOService.h", "libkern/OSKextLib.h", "mach/kmod.h", "pexpert/pexpert.h"):
                (temp / header).parent.mkdir()
                (temp / header).touch()
            exe = temp / ("probe.exe" if os.name == "nt" else "probe")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-std=c++17", "-O2", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", temp, "-I", ROOT / "package",
                            ROOT / "tests/nx729j_battery_probe.cpp", "-o", exe], check=True, cwd=folder,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            for failure in range(3):
                with self.subTest(failure=failure):
                    subprocess.run([exe, str(failure)], timeout=10, check=True)

    def test_power_source(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            temp = Path(folder)
            (temp / "kern").mkdir()
            (temp / "kern/thread.h").write_text("// host thread functions provided by the fixture\n")
            exe = temp / ("power.exe" if os.name == "nt" else "power")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-std=c++17", "-O2", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", temp, "-I", ROOT / "package",
                            ROOT / "tests/nx729j_power_source.cpp", "-o", exe], check=True, cwd=folder,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], timeout=10, check=True)

    def test_notifier_and_sample(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            options = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            flags = [*compiler, "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
            objects = []
            for name in ("QcomGlink", "QcomQrtr"):
                obj = Path(folder) / (name + ".o")
                subprocess.run([*flags, "-x", "c", "-std=c11", "-c", ROOT / f"package/{name}.c",
                                "-o", obj], **options)
                objects.append(obj)
            exe = Path(folder) / ("sample.exe" if os.name == "nt" else "sample")
            ctor_check = ["-Wglobal-constructors"] if Path(CXX).stem in ("clang++", "zig") else []
            subprocess.run([*flags, *ctor_check, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_battery_sample.cpp", *objects, "-o", exe], **options)
            subprocess.run([exe], timeout=20, **options)
