"""Exercise the actual XNU powered-hub worker using a deterministic fake kernel."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class HostStart(unittest.TestCase):
    def test_worker(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        kit = ROOT / "package"
        source = (kit / "NxHostStart.cpp").read_text(encoding="utf-8")
        # XNU headers and the weak DP callback are supplied by the model.
        source = "\n".join(s for s in source.splitlines()
                           if not s.startswith(("#include <", 'extern "C" bool sheng_dp_is_active(')))
        self.assertEqual(source.count('__asm__ volatile("dsb sy" ::: "memory");'), 1)
        source = source.replace('__asm__ volatile("dsb sy" ::: "memory");', 'barrier();')
        # HostMemory allocation is separately executed in test_nx729j_host_memory.
        # Keep the actual SMMU domain and use the same I/O model as BoardHost.
        domain = (kit / "NxHostDma.h").read_text(encoding="utf-8")
        cutoff = domain.index("#if defined(__APPLE__) && defined(__aarch64__)")
        domain = domain[:cutoff] + "namespace nx_usb::dma { using HostDma=HostDomain<HostWire>; }\n"
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "entry.cpp").write_text(source, encoding="utf-8")
            (folder / "NxHostDma.h").write_text(domain, encoding="utf-8")
            exe = folder / ("worker.exe" if os.name == "nt" else "worker")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder,
                            "-I", kit, ROOT / "tests/nx729j_host_start.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            # A successful SMMU handoff consumes one boot, including all
            # subsequent failure paths. Use a fresh process for each.
            for mode in ("retry", "store", "unplug", "phy", "geometry", "dp-idle"):
                with self.subTest(mode=mode):
                    subprocess.run([exe, mode], cwd=folder, check=True, timeout=10)
