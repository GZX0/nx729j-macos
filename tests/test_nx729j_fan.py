"""Host-only checks of the NX729J fan snapshot with a read-only mock."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class FanSense(unittest.TestCase):
    def test_tach_and_optional_pwm(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("fan.exe" if os.name == "nt" else "fan")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_fan_host.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
            subprocess.run([exe,"route"], check=True, cwd=folder, timeout=10)
            subprocess.run([exe,"rail","l16b"], check=True, cwd=folder, timeout=10)
            rows = subprocess.check_output([exe, "cache", "fan", "records"], cwd=folder, timeout=10).splitlines()
            report = runpy.run_path(str(ROOT / "scripts/nx729j-live.py"))["hardware_report"]
            self.assertEqual(len(rows), 40)
            for row in rows:
                with self.subTest(row=row):
                    self.assertEqual(report(row + b"\n", "fan"), row.decode("ascii"))


if __name__ == "__main__":
    unittest.main()
