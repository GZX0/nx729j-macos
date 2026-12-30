"""Run the board GLINK transport with memory-backed PMIC peers."""
import ast
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


class Glink(unittest.TestCase):
    def test_board_inputs(self):
        # Run just the macOS board object loop with a recording compiler.
        # UniXNU tree.assemble links this device's package to kits/sheng.
        path = ROOT / "scripts/build-gop-legacy-display-27.py"
        tree = ast.parse(path.read_text(encoding="utf-8"))
        calls = []
        env = dict(MACOS=True, KITS=ROOT / "package", board_dir=Path("obj"),
                   compile_c=lambda src, dst, extra: calls.append((src, dst)),
                   board_objects=[], input_objects=[])
        loop, = [n for n in tree.body if isinstance(n, ast.For) and any(
            isinstance(v, ast.Constant) and v.value == "QcomGlink" for v in ast.walk(n.iter))]
        join, = [n for n in tree.body if isinstance(n, ast.AugAssign)
                 and getattr(n.target, "id", "") == "input_objects" and getattr(n.value, "id", "") == "board_objects"]
        self.assertLess(loop.lineno, join.lineno)
        exec(compile(ast.Module([loop, join], []), str(path), "exec"), env)
        obj = Path("obj/QcomGlink.o")
        self.assertEqual([src for src, dst in calls if dst == obj], [ROOT / "package/QcomGlink.c"])
        self.assertEqual(env["input_objects"].count(obj), 1)
        self.assertTrue(any(isinstance(n, ast.List) and n.lineno > join.lineno and
                            any(isinstance(x, ast.Constant) and x.value == "ar" for x in n.elts) and
                            any(isinstance(x, ast.Starred) and getattr(x.value, "id", "") == "input_objects"
                                for x in n.elts) for n in ast.walk(tree)))
        names = {v.value for n in tree.body if isinstance(n, ast.AugAssign) and
                 getattr(n.target, "id", "") == "sources" for v in ast.walk(n.value) if isinstance(v, ast.Constant)}
        self.assertTrue({"QcomGlink.c", "QcomGlink.h"} <= names)

    @unittest.skipUnless(CC, "requires a C11 compiler")
    def test_rx_done_backpressure(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            exe = Path(folder) / ("glink.exe" if os.name == "nt" else "glink")
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-I", ROOT / "package", ROOT / "package/QcomGlink.c", ROOT / "tests/nx729j_glink.c",
                            "-o", exe], **opts)
            subprocess.run([exe], timeout=10, **opts)
