"""Compile the NX729J callback adapter and A17 file selector with host fakes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or CXX

# Standalone checkout without the 2e10ce0 submodule. Only the fields used by
# this test are needed. When available, compile against its real qbt.h.
QBT = """\
struct qbt;
struct qbt_info {
    unsigned state;
    int error;
    uint32_t baud, product, soc;
    uint16_t rom, patch;
    char firmware[64];
};
struct qbt_platform {
    void *context;
    int (*firmware_get)(void *, const char *, const uint8_t **, size_t *);
    void (*firmware_put)(void *, const uint8_t *, size_t);
};
extern "C" void qbt_get_info(const struct qbt *, struct qbt_info *);
extern "C" int qbt_boot(struct qbt *, uint32_t, const uint8_t [6]);
"""


@unittest.skipUnless(CXX and CC, "requires C11 and C++17 compilers")
class BtSession(unittest.TestCase):
    def test_nx_driver_has_no_tablet_dma_fallback_or_sw_ctrl_access(self):
        src = (ROOT / "package/BluetoothProbe.cpp").read_text(encoding="utf-8")
        def function(start):
            off = src.index(start)
            return src[off:src.index("\n}", off)+2]

        code = ("""#include <assert.h>
#include <stdint.h>
#include <errno.h>
static unsigned reads;
static constexpr unsigned kBtEnable = 81;
struct Pins {
    unsigned operator[](unsigned offset) const {
        assert(reads < 5 && offset == 1 + (reads == 4 ? 81u : 76u + reads) * 1024);
        ++reads;
        return 1;
    }
};
struct { struct { Pins va; } tlmm; bool clocked, gated; } bt;
""" + function("int resources()") + "\n" + function("uint32_t linePins()") + "\n" + function(
            "void disarmRxWake()") + "\n" + function("int clockVote(") + "\n" + function(
            'extern "C" void sheng_bt_sleep_quiesce(void) {') + """
int main() {
    assert(resources() == -ENOTSUP && !reads);
    for (unsigned r=0;r<4;++r) {
        bt.clocked=bool(r&1); bt.gated=bool(r&2);
        disarmRxWake();
        sheng_bt_sleep_quiesce();
        assert(clockVote(nullptr,false)==-EBUSY && !reads);
        assert(clockVote(nullptr,true)==(r==1?0:-EIO) && !reads);
    }
    assert(linePins() == 31 && reads == 5);
}
""")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            inp = Path(folder) / "restricted.cpp"
            inp.write_text(code, encoding="utf-8")
            exe = Path(folder) / ("restricted.exe" if os.name == "nt" else "restricted")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DNX729J_WCN=1",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", inp, "-o", exe],
                           cwd=folder, check=True, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], cwd=folder, check=True, timeout=10)

    def test_firmware_callbacks(self):
        probe = (ROOT / "package/BluetoothProbe.cpp").read_text(encoding="utf-8")
        guard = "#if defined(NX729J_WCN) && NX729J_WCN"
        start = probe.index(guard, probe.index("void release(void *"))
        end = probe.index("void log(void *", start)
        call = probe.index(guard, probe.index("bt.initializing=true;"))
        done = probe.index("bt.initializing=false;", call) + len("bt.initializing=false;")
        self.assertIn("nativeRx,firmware,firmwarePut,log", probe)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            pins = probe.index("constexpr uint32_t uartPinConfig(")
            pin_config = probe[pins:probe.index("\n}", pins) + 2]
            (Path(folder) / "Callbacks.inc").write_text(pin_config + "\n" + probe[start:end], encoding="utf-8")
            (Path(folder) / "BootCall.inc").write_text(probe[call:done] + "\n", encoding="utf-8")
            transport = probe.index("nx_bt::Transport::Source nxTransport(")
            (Path(folder) / "Transport.inc").write_text(probe[transport:probe.index("\n#endif", transport)]
                                                         + "\n", encoding="utf-8")
            audit = probe.index("namespace {\n// A separate executor")
            dispatch = probe.index('extern "C" void sheng_bluetooth_probe(', audit)
            (Path(folder) / "Audit.inc").write_text(probe[audit:probe.rindex("#endif", audit, dispatch)]
                                                     + probe[dispatch:], encoding="utf-8")
            headers = Path(os.environ.get("QCA_BLUETOOTH_DIR", ROOT / "drivers/QcaBluetooth")) / "include"
            if not (headers / "qbt.h").is_file():
                headers = Path(folder)
                (headers / "qbt.h").write_text(QBT, encoding="utf-8")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            flags = ["-Wall", "-Wextra", "-Werror", "-O2", "-UNDEBUG", "-I", ROOT / "package"]
            cc = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            cxx = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            selector = Path(folder) / "selector.o"
            subprocess.run([*cc, "-x", "c", "-std=c11", *flags, "-c", ROOT / "package/NxBtFirmware.c",
                            "-o", selector], cwd=folder, check=True, env=env)
            if Path(CXX).stem == "zig" or "clang" in Path(CXX).stem:
                flags.append("-Wglobal-constructors")
            for board in (1, 0):
                with self.subTest(NX729J_WCN=board):
                    exe = Path(folder) / (f"session-{board}.exe" if os.name == "nt" else "session")
                    subprocess.run([*cxx, "-std=c++17", *flags, "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                                    f"-DNX729J_WCN={board}", "-I", folder, "-I", headers.resolve(),
                                    ROOT / "tests/nx729j_bt_session.cpp", selector, "-o", exe],
                                   cwd=folder, check=True, env=env)
                    subprocess.run([exe], cwd=folder, check=True, timeout=10)
