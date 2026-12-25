"""ADSP range and firmware source checks. NX729J_ADSP_MODEM optionally names a local raw modem.img."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for ADSP tests")
class Adsp(unittest.TestCase):
    def test_carveouts_and_sources(self):
        source = (PACKAGE / "AdspProbe.cpp").read_text(encoding="utf-8")
        start = source.index("int openFirmware(")
        end = source.index("void shutdownDsp(", start)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "NxAdspSources.inc").write_text(source[start:end], encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            options = dict(cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
            flags = [*compiler, "-Wall", "-Wextra", "-Werror", "-I", folder, "-I", PACKAGE]
            objects = []
            for name in ("FatVolume", "QcomMdt"):
                obj = Path(folder) / (name + ".o")
                subprocess.run([*flags, "-x", "c", "-std=c11", "-c", PACKAGE / (name + ".c"), "-o", obj], **options)
                objects.append(obj)
            for board in (0, 1):
                with self.subTest(nx729j=board):
                    exe = Path(folder) / ("test.exe" if os.name == "nt" else "test")
                    subprocess.run([*flags, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                                    f"-DNX729J_ADSP={board}", ROOT / "tests/nx729j_adsp_host.cpp", *objects,
                                    "-o", exe], **options)
                    modem = os.environ.get("NX729J_ADSP_MODEM")
                    args = [Path(modem).resolve()] if board and modem else []
                    subprocess.run([exe, *args], timeout=20, **options)
