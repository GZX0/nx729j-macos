#!/usr/bin/env python3
"""Build the optional NX729J no-copy macOS user client from the pinned display sources."""
import argparse
import hashlib
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile

ROT = Path(__file__).resolve().parents[1] / "package/nx729j-rotation"
LABEL = "org.unixnu.nx729j.rotate"
GOP_SHA = {
    "NativeGOPWire.h": "6e28d74dbf9c4a3df7fcf497e308830b45a7e7fa5d316be13e8af35324d3d3ec",
    "NativeHalfCodes.h": "a7271b437deb79b1c5e2fc59e6d06a70ba07edca7155ba408222de978c48dcef",
}


def compile_worker(drivers, output):
    if output.exists():
        raise FileExistsError(output)
    sources = runpy.run_path(str(ROT / "stage_presenter.py"))["stage_desktop"](drivers / "AdrenoMetal")
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        gpu, gop = root / "AdrenoMetal", root / "GopFramebuffer"
        gpu.mkdir()
        gop.mkdir()
        for name, sha in GOP_SHA.items():
            data = (drivers / "GopFramebuffer" / name).read_bytes().replace(b"\r\n", b"\n")
            if hashlib.sha256(data).hexdigest() != sha:
                raise ValueError("unexpected GOP header " + name)
            (gop / name).write_bytes(data)
        for name, source in sources.items():
            (gpu / name).write_text(source, encoding="ascii", newline="\n")
        worker = root / "nx729j-rotate"
        subprocess.run(["xcrun","--sdk","macosx","clang++","-std=c++17","-arch","arm64","-Os",
                        "-fobjc-arc","-Wall","-Wextra","-Werror","-mmacosx-version-min=14.0",
                        gpu / "DesktopRotation.mm","-o",worker,"-framework","Foundation",
                        "-framework","Metal","-framework","IOKit"], check=True)
        subprocess.run(["codesign","--force","--sign","-","--identifier",LABEL,"--timestamp=none",worker],check=True)
        subprocess.run(["codesign","--verify","--strict",worker],check=True)
        subprocess.run(["xcrun","lipo",worker,"-verify_arch","arm64"],check=True)
        if not all(token in worker.read_bytes() for token in (b"NX729JRotationABI", b"nx729j_rotate_bgra", b"nx729j_rotate_u8")):
            raise ValueError("incomplete client")
        with output.open("xb") as dst, worker.open("rb") as src:
            shutil.copyfileobj(src,dst)
        output.chmod(0o755)
    print("NX729J rotation SHA256",hashlib.sha256(output.read_bytes()).hexdigest())


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("drivers", type=Path, help="pinned UniXNU drivers directory")
    cli.add_argument("output", type=Path, help="new Mach-O path")
    args = cli.parse_args()
    compile_worker(args.drivers.resolve(), args.output.resolve())
