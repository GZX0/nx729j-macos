"""Run WifiProbe.cpp's NX729J endpoint probe with inert PCI and DMA windows."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / "package"
CXX = os.environ.get("CXX") or shutil.which("zig") or shutil.which("clang++") or shutil.which("g++")


class WifiEndpoint(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_endpoint_probe(self):
        source = (PKG / "WifiProbe.cpp").read_text(encoding="utf-8")
        start = source.index("void endpointProbe(")
        body = source[start:source.index("\n}", start) + 2]
        # Real PCI hardware returns a mask after the all-ones sizing write.
        read = "const uint32_t mask = c[0x10 / 4];"
        self.assertEqual(body.count(read), 1)
        body = body.replace(read, "const uint32_t mask = readBarMask(c);")
        window = next(line for line in source.splitlines() if line.startswith("constexpr uint64_t kMemBase ="))
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "Endpoint.inc").write_text(window + "\n" + body + "\n", encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            flags = ["-UNDEBUG", "-DNX729J_WCN=1", "-Wall", "-Wextra", "-Werror", "-I", PKG, "-I", folder]
            env = dict(os.environ, TMP=tmp, TEMP=tmp)
            objects = []
            for source in (PKG / "FatVolume.c", PKG / "NxWifiFirmware.c"):
                obj = folder / (source.stem + ".o")
                subprocess.run([*compiler, "-x", "c", "-std=c11", *flags, "-c", source, "-o", obj],
                               cwd=folder, env=env, check=True)
                objects.append(obj)
            exe = folder / ("endpoint.exe" if os.name == "nt" else "endpoint")
            subprocess.run([*compiler, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++", *flags,
                            ROOT / "tests/nx729j_wifi_endpoint.cpp", *objects, "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], cwd=folder, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
