"""Exercise NTB16 validation, scoped Ethernet frames and ordered carrier changes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get('CXX') or shutil.which('clang++') or shutil.which('g++') or shutil.which('zig')


@unittest.skipUnless(CXX, 'requires a C++17 compiler')
class UsbNcm(unittest.TestCase):
    def test_framing(self):
        compiler = [CXX, 'cc'] if Path(CXX).stem == 'zig' else [CXX]
        flags = ['-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-UNDEBUG', '-fno-exceptions',
                 '-fno-rtti', '-nostdinc++', '-I', ROOT / 'package']
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == 'nt' else None) as tmp:
            folder = Path(tmp)
            exe = folder / ('ncm.exe' if os.name == 'nt' else 'ncm')
            subprocess.run([*compiler, *flags, ROOT / 'tests/nx729j_ncm.cpp', '-o', exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True, timeout=100)
            subprocess.run([exe], cwd=folder, check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
