"""Exercise the two TLMM inputs with mock mappings and a simulated clock."""
import os
import runpy
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class GameSwitch(unittest.TestCase):
    def test_query(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("game.exe" if os.name == "nt" else "game")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_game_switch.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            lines = subprocess.check_output([exe], cwd=folder, timeout=10).splitlines()
        self.assertEqual(len(lines), 19)
        parse = runpy.run_path(str(ROOT / "scripts/nx729j-live.py"))["hardware_report"]
        for line in lines[:8]:
            self.assertEqual(parse(line, "accessory"), line.decode())
        for line in lines[8:]:
            self.assertEqual(parse(line, "buses"), line.decode())


if __name__ == "__main__":
    unittest.main()
