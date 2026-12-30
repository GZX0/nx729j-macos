"""Exercise the two manual gates with the existing memory-backed GLINK peer."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for GLINK tests")
class StagedLink(unittest.TestCase):
    def test_staged_worker(self):
        source = (ROOT / "package/AdspProbe.cpp").read_text(encoding="utf-8")
        thread = source[source.index("void adspThread("):source.index("}  // namespace", source.index("void adspThread("))]
        self.assertLess(thread.index("!start()"), thread.index("nxStagedWorker()"))
        self.assertLess(thread.index("nxStagedWorker()"), thread.index("!startGlink()"))
        self.assertIn("if (nxStagedBoot()) {nxStagedWorker(); return;}", thread)
        self.assertIn("nxStagedAbort()", thread[thread.index("!nxWaitForTouch()"):thread.index("struct StopOnExit")])
        self.assertIn("nxStagedAbort()", thread[thread.index("~StopOnExit()"):thread.index("nxStop()")])
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            # Reuse the real GLINK, QRTR and PMIC fixture without modifying the original tests.
            fixture = (ROOT / "tests/nx729j_battery_sample.cpp").read_text(encoding="utf-8")
            self.assertEqual(fixture.count("int main() {"), 1)
            (Path(folder) / "StagedFixture.inc").write_text(
                fixture.replace("int main() {", "static void batteryBasics() {"), encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            flags = [*compiler, "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            objects = []
            for name in ("QcomGlink", "QcomQrtr"):
                obj = Path(folder) / (name + ".o")
                subprocess.run([*flags, "-x", "c", "-std=c11", "-c", ROOT / f"package/{name}.c",
                                "-o", obj], **opts)
                objects.append(obj)
            exe = Path(folder) / ("staged.exe" if os.name == "nt" else "staged")
            subprocess.run([*flags, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-I", folder, "-I", ROOT / "tests", ROOT / "tests/nx729j_staged_link.cpp",
                            *objects, "-o", exe], **opts)
            subprocess.run([exe], timeout=20, **opts)
