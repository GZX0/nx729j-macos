"""Host regressions for QRTR framing, flow control and GLINK link changes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "requires a C11 compiler")
class QrtrLink(unittest.TestCase):
    def test_router_and_flow_control(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            exe = Path(folder) / ("router.exe" if os.name == "nt" else "router")
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                            ROOT / "package/QcomQrtr.c", ROOT / "package/tests/qrtr_host.c", "-o", exe], **opts)
            result = subprocess.run([exe], stdout=subprocess.PIPE, timeout=10, **opts)
            self.assertRegex(result.stdout, rb"PASS qrtr and service locator: [1-9][0-9]+ checks")

    def test_worker_queue(self):
        source = (ROOT / "package/AdspProbe.cpp").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            pieces = []
            for start, end in (("unsigned registeredClients()", "void wake(uint32_t bits)"),
                               ("void clientState(", "void clientReceive(")):
                at = source.index(start)
                pieces.append(source[at:source.index(end, at)])
            (Path(folder) / "Worker.inc").write_text("\n".join(pieces), encoding="utf-8")
            cxx = os.environ.get("CXX", CC)
            compiler = [cxx, "cc"] if Path(cxx).stem == "zig" else [cxx]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            for board in (0, 1):
                with self.subTest(nx729j=board):
                    exe = Path(folder) / (f"queue{board}" + (".exe" if os.name == "nt" else ""))
                    subprocess.run([*compiler, "-x", "c++", "-std=c++17", "-fno-rtti", "-fno-exceptions",
                                    "-nostdinc++", "-Wall", "-Wextra", "-Werror", "-O2", "-UNDEBUG",
                                    "-I", folder, f"-DNX729J_ADSP={board}",
                                    ROOT / "tests/nx729j_qrtr_worker.cpp", "-o", exe], **opts)
                    subprocess.run([exe], timeout=10, **opts)

    def test_link_callbacks(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            options = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            # Real optional clients are absent on the host. Supply local stubs
            # and suppress the corresponding always-true address diagnostic.
            flags = [*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                     "-Dweak_import=unused", "-Wno-address", "-I", ROOT / "package"]
            for board in (0, 1):
                with self.subTest(nx729j=board):
                    exe = Path(folder) / (f"qrtr{board}" + (".exe" if os.name == "nt" else ""))
                    subprocess.run([*flags, f"-DNX729J_ADSP={board}", ROOT / "package/ShengQrtr.c",
                                    ROOT / "package/QcomQrtr.c", ROOT / "tests/nx729j_qrtr_link.c",
                                    "-o", exe], **options)
                    subprocess.run([exe], timeout=10, **options)


if __name__ == "__main__":
    unittest.main()
