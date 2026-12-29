"""Verify redmagic thermistor conversions against the A17 NTCG104EF104 table."""
import bisect
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
CURVE_HASH = "ac684d77f64a5d7a9cc917b3abe2b1460e565b2187936c9097c51d39a34cf60e"


class RedMagicNtc(unittest.TestCase):
    def curve(self):
        source = (ROOT / "package/QcomAdc7Therm.h").read_text(encoding="utf-8")
        pairs = [(int(r), int(q)) for r, q in re.findall(r"\{\s*(\d+),\s*(-?\d+) \}", source)]
        self.assertEqual(len(pairs), 168)
        binary = b"".join(struct.pack("<ii", *pair) for pair in pairs)
        self.assertEqual(hashlib.sha256(binary).hexdigest(), CURVE_HASH)
        self.assertEqual([q for r, q in pairs], [1024 * c for c in range(-40, 128)])
        return [-r for r, q in pairs]

    def test_curve_and_units(self):
        self.assertEqual(self.curve()[65], -100000)

    @unittest.skipUnless(CC, "requires C++17")
    def test_adc_reference(self):
        compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("adc.exe" if os.name == "nt" else "adc")
            subprocess.run([*compiler, "-std=c++17", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / "tests/nx729j_adc_convert.cpp", "-o", exe], cwd=folder, check=True,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            rows = subprocess.check_output([exe], cwd=folder, text=True, timeout=15).splitlines()
        x = self.curve()
        self.assertEqual(len(rows), 16384)
        accepted = []
        for code, row in enumerate(rows):
            r = code * 100000 // (16384 - code)
            i = bisect.bisect_left(x, -r)
            if i in (0, 168):
                q = (-40 if not i else 127) * 1024
            else:
                q = (i - 41) * 1024 + (-r - x[i-1]) * 1024 // (x[i] - x[i-1])
            valid = x[0] <= -r <= x[-1] and -30*1024 <= q <= 110*1024
            mc = ((abs(q)*1000 + 512) // 1024) * (-1 if q < 0 else 1)
            want = [code, q, r if valid else 0, mc if valid else 0]
            self.assertEqual(list(map(int, row.split())), want)
            if valid:
                accepted.append((code, mc))
        self.assertIn((8192, 25000), accepted)
        self.assertGreater(len(accepted), 14000)
        self.assertTrue(all(b[0] == a[0]+1 and b[1] <= a[1] for a, b in zip(accepted, accepted[1:])))
