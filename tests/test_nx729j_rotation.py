"""Validate the patched NX729J presenter, with no Apple SDK or device access."""
import hashlib
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
REF = ROOT.parent / "_refs"
GOP = Path(os.environ.get("NX729J_GOP_SOURCE", REF / "GopFramebuffer-53f49cd")).resolve()
METAL = Path(os.environ.get("NX729J_METAL_SOURCE", REF / "nx729j-scanout-0531d41")).resolve()
ROT = ROOT / "package/nx729j-rotation"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
PATCH = ROOT / "patches/nx729j-display.patch"
STAGE = runpy.run_path(str(ROT / "stage_presenter.py"))


class Rotation(unittest.TestCase):
    @unittest.skipUnless((METAL / "GpuScanoutPresenter.h").is_file(), "pinned AdrenoMetal checkout required")
    def test_production_matches_fixture(self):
        real = STAGE["stage_desktop"](METAL)
        check = STAGE["stage_offscreen"](METAL)
        for name in ("NativeRotation.inc", "GpuScanoutPresenter.h", "RotationLayout.h"):
            self.assertEqual(check[name], real[name])
        self.assertEqual(set(real) - set(check), {"RotationProtocol.h", "DesktopRotation.mm"})
        self.assertNotIn("GpuScanoutClient.h", real)
        body = real["DesktopRotation.mm"]
        for blocked in ("memcpy(", "readBytes", "nxland::blit", "Fixture", "NGP_METHOD_PRESENT"):
            self.assertNotIn(blocked, body)
        shader = real["NativeRotation.inc"]
        order = ["[encoder endEncoding]", "!begin(context)", "[commands commit]", "[commands waitUntilCompleted]",
                 "commands.status == MTLCommandBufferStatusCompleted"]
        self.assertEqual([shader.index(s) for s in order], sorted(shader.index(s) for s in order))

    @unittest.skipUnless((GOP / "NativeGOPPresenter.cpp").is_file() and CXX, "pinned GopFramebuffer and C++17 required")
    def test_rotation_abi_and_driver(self):
        pins = {"NativeGOPPresenter.cpp":"6260912583decf8c4374085c5021cffa2f59898fd5c2873d75871196839dab66",
                "NativeLegacyDisplay.cpp":"411696fc760e1f6a9c5d6c25abc9e738b67182ca29167c03d4e296e83da0a9f8",
                "NativeGOPWire.h":"6e28d74dbf9c4a3df7fcf497e308830b45a7e7fa5d316be13e8af35324d3d3ec"}
        with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as td:
            folder = Path(td).resolve()
            gpu = folder / "AdrenoMetal"
            fb = folder / "GopFramebuffer"
            gpu.mkdir()
            fb.mkdir()
            for name, sha in pins.items():
                data = (GOP / name).read_bytes().replace(b"\r\n", b"\n")
                self.assertEqual(hashlib.sha256(data).hexdigest(),sha)
                (fb / name).write_bytes(data)
            # Avoid applying to an enclosing working tree, including on Windows.
            subprocess.run(["git","init","-q"], cwd=fb, check=True)
            subprocess.run(["git","-c","core.autocrlf=false","apply",PATCH], cwd=fb, check=True)
            subprocess.run(["git","apply","--reverse","--check",PATCH], cwd=fb, check=True)
            display = (fb / "NativeLegacyDisplay.cpp").read_text()
            self.assertLess(display.index("nxCpuFence && !nxCpuReady(request)"), display.index("&& nxOfferFrame(memory"))
            self.assertLess(display.index("&& nxOfferFrame(memory"), display.index("copied=nx_legacy_blit"))
            for guard in ("!nxLandscape && early==1", "nx_rotation_withdraw(d->nxTicket)",
                          "d->nxTicket!=a->ticket", "nxCancelOffer();", "!nxProducerReady"):
                self.assertIn(guard,display)
            source = (fb / "NativeGOPPresenter.cpp").read_text()
            source = "\n".join(line for line in source.splitlines() if not line.startswith("#include <"))
            (fb / "Presenter.inc").write_text(source.replace('"dsb oshst"','""'))
            shutil.copyfile(ROT / "RotationProtocol.h",gpu / "RotationProtocol.h")
            exe = folder / ("rotation.exe" if os.name=="nt" else "rotation")
            compiler = [CXX,"cc"] if Path(CXX).stem=="zig" else [CXX]
            subprocess.run([*compiler,"-std=c++17","-fno-exceptions","-fno-rtti","-nostdinc++",
                            "-Wall","-Wextra","-Werror","-I",fb,"-I",gpu,
                            ROOT / "tests/nx729j_rotation_host.cpp","-o",exe],
                           cwd=folder, check=True,env=dict(os.environ,TMP=td,TEMP=td))
            subprocess.run([exe],cwd=folder,check=True,timeout=10)


if __name__ == "__main__":
    unittest.main()
