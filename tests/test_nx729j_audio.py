"""Exercise the NX729J pin observer and actual Sheng mode guard without MMIO."""
import os
import runpy
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class Audio(unittest.TestCase):
    def test_audio(self):
        src = (ROOT / "package/AudioProbe.cpp").read_text(encoding="utf-8")
        start = src.index('extern "C" void sheng_audio_probe(void) {')
        guard = src[start:src.index("    if (!gAudioStorage) gAudioStorage", start)]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            flags = [*compiler, "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                     "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++"]
            source = Path(folder) / "guard.cpp"
            source.write_text("""
#include <errno.h>
#include <assert.h>
#define NX729J_AUDIO 1
static int native_audio_stats[16];
static unsigned arg;
static bool PE_parse_boot_argn(const char *, unsigned *out, unsigned) { *out = arg; return true; }
""" + guard + """
    assert(false);
}
int main() {
    for (arg = 0; arg <= 16; ++arg) {
        native_audio_stats[0] = 0;
        sheng_audio_probe();
        assert(native_audio_stats[0] == (arg && arg < 16 ? -ENOTSUP : 0));
    }
}
""", encoding="utf-8")
            reader = src.index('extern "C" int nx_audio_status(')
            (Path(folder) / "audio_reader.inc").write_text(
                src[reader:src.index("\n}", reader)+2], encoding="utf-8")
            for file in [ROOT / "tests/nx729j_audio.cpp", ROOT / "tests/nx729j_wcd.cpp", source,
                         ROOT / "tests/nx729j_audio_before_claim.cpp"]:
                exe = Path(folder) / (file.stem + (".exe" if os.name == "nt" else ""))
                subprocess.run([*flags, "-I", folder, file, "-o", exe], **opts)
                lines = subprocess.check_output([exe], timeout=10, cwd=folder).splitlines()
                if os.name == "nt":
                    for attempt in range(10):
                        try:
                            exe.unlink()
                            break
                        except PermissionError:
                            if attempt == 9:
                                raise
                            time.sleep(0.1)
                if file.name == "nx729j_audio.cpp":
                    self.assertEqual(len(lines), 10)
                    parse = runpy.run_path(str(ROOT / "scripts/nx729j-live.py"))["hardware_report"]
                    for line in lines:
                        self.assertEqual(parse(line, "audio"), line.decode())
