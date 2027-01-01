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
    def network(self, arm):
        zig = Path(CXX).stem == "zig"
        compiler = [CXX, "cc"] if zig else [CXX]
        source = ROOT / "package/NxNcmEthernet.cpp"
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            for unit in (source, ROOT / "package/NxNcmKernel.h"):
                for s in unit.read_text().splitlines():
                    if s.startswith("#include <"):
                        header = folder / s[10:-1]
                        header.parent.mkdir(exist_ok=True, parents=True)
                        header.write_text('#include "nx729j_ncm_kit.h"\n')
            env = dict(os.environ, TMP=tmp, TEMP=tmp)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-fno-exceptions",
                     "-fno-rtti", "-nostdinc++", "-I", folder, "-I", ROOT/"package", "-I", ROOT/"tests"]
            if arm:
                if not zig and "clang" not in Path(CXX).stem:
                    self.skipTest("requires Apple ARM64 codegen")
                target = "aarch64-macos" if zig else "arm64-apple-macos"
                out = folder / "ethernet.o"
                subprocess.run([*compiler, "-target", target, *flags, "-Oz", "-ffreestanding",
                                "-fapple-kext", "-DNX_NET_ARM", "-c", source, "-o", out],
                               env=env, cwd=folder, check=True, timeout=100)
                data = out.read_bytes()
                self.assertEqual(data[:8], bytes.fromhex("cf fa ed fe 0c 00 00 01"))
                for name in ("_nx_ncm_available", "_nx_ncm_attach", "__ZTV13NxNcmEthernet",
                             "__GLOBAL__sub_I_NxNcmEthernet.cpp", "NX729JUSBNetwork"):
                    self.assertIn(name.encode()+b"\0", data, name)
                for name in (b"IO80211", b"_nx_acm_status", b"_ifnet_set_", b"IOClassNameOverride"):
                    self.assertNotIn(name, data)
            else:
                out = folder / ("kit.exe" if os.name == "nt" else "kit")
                subprocess.run([*compiler, *flags, "-O1", ROOT/"tests/nx729j_ncm_kit.cpp", "-o", out],
                               env=env, cwd=folder, check=True, timeout=100)
                for mode in range(7):
                    with self.subTest(mode=mode):
                        subprocess.run([out, str(mode)], cwd=folder, check=True, timeout=10)

    def test_ethernet(self):
        self.network(False)

    def test_ethernet_arm(self):
        self.network(True)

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
