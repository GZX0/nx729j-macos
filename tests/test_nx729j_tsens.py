"""Verify TSENS sampling against the NX729J register and profile boundaries."""
import os
import runpy
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class Tsens(unittest.TestCase):
    def test_tsens(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("tsens.exe" if os.name == "nt" else "tsens")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
                            "-fno-rtti", ROOT / "tests/nx729j_tsens_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            records = subprocess.check_output([exe], cwd=folder, timeout=10).splitlines()
        live = runpy.run_path(str(ROOT / "scripts/nx729j-live.py"))
        dp = [line for line in records if line.startswith(b"DPSW ")]
        self.assertEqual(len(dp), 7)
        for line in dp:
            self.assertEqual(live["hardware_report"](line, "dpsw"), line.decode())
        records = [line for line in records if line not in dp]
        parse = live["temperature_report"]
        self.assertEqual(len(records), 46)
        reports = [parse(line) for line in records]
        names = ("aoss-0 cpuss-0 cpuss-1 cpuss-2 cpuss-3 cpu-1-0 cpu-1-1 cpu-1-2 cpu-1-3 cpu-1-4 "
                 "cpu-1-5 cpu-1-6 cpu-1-7 cpu-1-8 cpu-1-9 cpu-1-10 aoss-1 cpu-0-0 cpu-0-1 cpu-0-2 "
                 "nspss-0 nspss-1 nspss-2 nspss-3 video ddr mdmss-0 mdmss-1 mdmss-2 mdmss-3 camera-0 "
                 "camera-1 aoss-2 gpuss-0 gpuss-1 gpuss-2 gpuss-3 gpuss-4 gpuss-5 gpuss-6 gpuss-7").split()
        for i, key in enumerate(names):
            t = 70 + (i // 16)*10 + (i % 16)/10
            self.assertIn(f"coverage=1/41 hottest={key}@{t:.1f}C alarm_zones={key} ", reports[i])
        for i, temp in enumerate(("-40.0", "150.0"), 41):
            self.assertIn(f"coverage=41/41 hottest=aoss-0@{temp}C", reports[i])
            self.assertIn(f"camera={temp}C", reports[i])
        self.assertIn("coverage=41/41 hottest=gpuss-7@50.8C alarm_zones=cpu-1-7", reports[43])
        self.assertIn("aoss=50.0C cpuss=30.4C nspss=40.7C mdmss=41.3C video=40.8C camera=41.5C", reports[43])
        self.assertIn("coverage=9/41", reports[44])
        self.assertIn("coverage=29/41", reports[45])
        raw = records[43]
        for bad in (raw[:-4], raw+b",0", raw.replace(b",508", b",499"), raw.replace(b",409", b",410"),
                    raw.replace(b",401", b",400"), raw.replace(b"300,301", b"300,na"),
                    raw.replace(b"300,301", b"300,1501"), raw.replace(b"/400,", b",400,"),
                    raw.replace(b" v=2001", b" v=1001"), raw.replace(b"ffff/1ff", b"ffff/3ff"),
                    raw.replace(b"300,301", b"300,0000"), raw.replace(b",312", b",313")):
            with self.subTest(row=bad), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                parse(bad)
