"""Exercise the real host DMA adapter against in-memory XNU descriptors."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class HostMemory(unittest.TestCase):
    def test_lifetime(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        header = (ROOT / "package/NxHostDma.h").read_text(encoding="utf-8")
        header = header.replace("#if defined(__APPLE__) && defined(__aarch64__) && defined(KERNEL)", "#if 1")
        header = "\n".join(line for line in header.splitlines()
                           if not line.startswith(("#include <", '#include "AppsSmmuLock.h"')))
        header = header.replace('__asm__ volatile ("dsb sy" ::: "memory");', 'dsb();')
        header = header.replace('__asm__ volatile ("dc cvac, %0" :: "r"(tables.ptr+i) : "memory");',
                                'cleanLine(tables.ptr+i);')
        header = header.replace('bzero(ptr,n);', 'zeroPages(ptr,n);')
        self.assertNotIn("__asm__", header)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "NxHostDma.h").write_text(header, encoding="utf-8")
            exe = folder / ("memory.exe" if os.name == "nt" else "memory")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder,
                            "-I", ROOT / "package", ROOT / "tests/nx729j_host_memory.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            subprocess.run([exe], cwd=folder, check=True, timeout=15)
