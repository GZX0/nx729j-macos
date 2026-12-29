"""Memory-only tests of the NX729J SSC client and the shared tablet encoders."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for sensor tests")
class Sensors(unittest.TestCase):
    def test_shared_listener_c11(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")
            if not cc:
                self.skipTest("a C11 compiler is required")
            compiler = [cc, "cc"] if Path(cc).stem == "zig" else [cc]
            exe = Path(folder) / ("listener.exe" if os.name == "nt" else "listener")
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-I", PACKAGE,
                            PACKAGE / "tests/sensors_fastrpc_host.c", PACKAGE / "QcomQrtr.c", "-o", exe], **opts)
            result = subprocess.run([exe], stdout=subprocess.PIPE, timeout=15, **opts)
            self.assertRegex(result.stdout, rb"PASS sensors_fastrpc: [1-9][0-9]+ checks")

    def test_qrtr_and_sensor_client(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            flags = [*compiler, "-Wall", "-Wextra", "-Werror", "-O2", "-UNDEBUG", "-I", PACKAGE]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            obj = Path(folder) / "qrtr.o"
            subprocess.run([*flags, "-x", "c", "-std=c11", "-c", PACKAGE / "QcomQrtr.c", "-o", obj], **opts)
            exe = Path(folder) / ("sensors.exe" if os.name == "nt" else "sensors")
            subprocess.run([*flags, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_sensors.cpp", obj, "-o", exe], **opts)
            subprocess.run([exe], timeout=15, **opts)
