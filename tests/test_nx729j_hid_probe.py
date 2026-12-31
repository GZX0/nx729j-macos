"""Single-controller USB2 hub probe, xHCI transport and IOHID bridge."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get('CXX') or shutil.which('clang++') or shutil.which('g++') or shutil.which('zig')


@unittest.skipUnless(CXX, 'requires a C++17 compiler')
class HidProbe(unittest.TestCase):
    def test_boot_input(self):
        compiler = [CXX, 'c++'] if Path(CXX).stem == 'zig' else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == 'nt' else None) as tmp:
            folder = Path(tmp)
            exe = folder / ('probe.exe' if os.name == 'nt' else 'probe')
            subprocess.run([*compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-UNDEBUG',
                            '-I', ROOT / 'package', '-I', ROOT / 'package/tests/keyboard-hid',
                            ROOT / 'tests/nx729j_hid_probe.cpp', '-o', exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True, timeout=150)
            subprocess.run([exe], cwd=folder, check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
