"""Build NX729J QUP clocked surveys, isolated echo and the actual XNU worker."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class Qup(unittest.TestCase):
    def build(self, stem, arm=False):
        zig = Path(CXX).stem == "zig"
        cc = [CXX, "cc"] if zig else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
                 "-fno-rtti", "-nostdinc++", "-UNDEBUG", "-I", ROOT / "package"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            env = dict(os.environ, TMP=tmp, TEMP=tmp)
            if arm:
                if not zig and "clang" not in Path(CXX).stem:
                    self.skipTest("requires clang or zig for Apple ARM64")
                stubs = runpy.run_path(str(ROOT / "tests/test_nx729j_usb_port.py"))["START_HEADERS"]
                stubs["libkern/libkern.h"] = "#pragma once\n#include <stddef.h>\nint snprintf(char *, size_t, const char *, ...);\n"
                stubs["IOKit/IOLib.h"] += "\nuint64_t mach_continuous_time();\n"
                stubs["sys/errno.h"] = ("#pragma once\n" + stubs["sys/errno.h"] +
                                        "\nenum { EALREADY=37, EAGAIN=35, EOVERFLOW=84 };")
                for name, text in stubs.items():
                    path = folder / name
                    path.parent.mkdir(exist_ok=True)
                    path.write_text(text, encoding="utf-8")
                out = folder / "Qup.o"
                target = "aarch64-macos" if zig else "arm64-apple-macos"
                subprocess.run([*cc, "-target", target, *flags, "-Oz", "-Wglobal-constructors",
                                "-fapple-kext", "-ffreestanding", "-DKERNEL=1", "-I", folder, "-c",
                                ROOT / "package" / stem, "-o", out], cwd=tmp, env=env, check=True)
                obj = out.read_bytes()
                self.assertEqual(obj[:8], bytes.fromhex("cf fa ed fe 0c 00 00 01"))
                for name in ("nx_qup_submit", "nx_qup_snapshot", "nx_adsp_qup_live", "nx_bt_qup_ready",
                             "armcpu_nx_qup_poll", "sm8550_gcc_update32", "nx_usb_thermals",
                             "nx_trigger_rail", "nx_battery_copy"):
                    self.assertIn(b"_" + name.encode() + b"\0", obj)
                for name in ("armcpu_spi_attach", "armcpu_spi_mask", "sheng_wcn_power_get",
                             "sm8550_geni_uart14_source", "qbt_boot"):
                    self.assertNotIn(b"_" + name.encode() + b"\0", obj)
                return
            exe = folder / ("qup.exe" if os.name == "nt" else "qup")
            subprocess.run([*cc, *flags, "-O2", ROOT / "tests" / stem, "-o", exe], cwd=tmp, env=env, check=True)
            subprocess.run([exe], cwd=tmp, env=env, timeout=12, check=True)

    @unittest.skipUnless(shutil.which("sh") and shutil.which("awk"), "sh and awk required")
    def test_operator(self):
        source = (ROOT / "scripts/nx729j-qup.sh").read_text(encoding="utf8")
        shell, awk = shutil.which("sh"), shutil.which("awk")
        fake = """
fake_id() { echo "$USER_ID"; }
fake_uname() { echo Darwin; }
fake_sleep() { :; }
fake_sysctl() {
    case "$1.$2" in
        -n.kern.nxqup_start) echo 0 ;;
        -n.kern.nxqup) printf '%s\\n' "$ROW" ;;
        -w.kern.nxqup_start=?|-w.kern.nxqup_start=1[01]) echo "$2" >&2 ;;
        *) exit 93 ;;
    esac
}
"""
        source = source.replace("/usr/bin/id", "fake_id").replace("/usr/bin/uname", "fake_uname")
        source = source.replace("/bin/sleep", "fake_sleep").replace("/usr/sbin/sysctl", "fake_sysctl")
        source = source.replace("/usr/bin/awk", '"' + Path(awk).as_posix() + '"')
        def run(row, *args, uid="0"):
            return subprocess.run([shell, "-c", fake + source, "test", *args], capture_output=True,
                                  text=True, env=dict(os.environ, USER_ID=uid, ROW=row), timeout=6)
        row = ""
        for n, label in enumerate(("uart", "left", "right", "hub4", "hub5", "loopback"), 1):
            row = (f"qup=done request={n} step=11 err=0 retained=0 initial=00000 taken=0040f "
                   f"cfg=000000 hz=19200000 wrap=300a0000 proto={2 if n in (1,6) else 3} rev=45 "
                   f"tx=16 rx=16 dma=00 irq=0 active=0000 writes={42 if n==6 else 4} echo={8 if n==6 else 0}")
            r = run(row, label)
            self.assertEqual((r.returncode, r.stdout.strip(), r.stderr.strip()), (0, row, f"kern.nxqup_start={n}"))
            hw = row.replace("cfg=000000", "cfg=100000")
            self.assertEqual(run(hw, label).returncode, int(n == 6))
            self.assertNotEqual(run(hw.replace("19200000","0"), label).returncode, 0)
            frac = row.replace("cfg=000000 hz=19200000", "cfg=002601 hz=7372800")
            self.assertEqual(run(frac, label).returncode, int(n not in (1, 6)))
        for invalid in (row+"\\nprivate", row.replace("retained=0","retained=1"), row[:-1]+"7",
                        row.replace("request=6","request=1"), row.replace("proto=2","proto=3"),
                        row.replace("active=0000","active=0001"), "qup=running request=6"):
            result=run(invalid, "loopback")
            self.assertNotEqual(result.returncode,0)
            self.assertEqual(result.stderr.strip(),"kern.nxqup_start=6")
            self.assertEqual(result.stdout,"")
        self.assertEqual(run(row, "loopback",uid="501").returncode,2)
        self.assertEqual(run(row, "loopback","again").returncode,2)
        self.assertEqual(run(row,"status",uid="501").stderr,"")

        reference=row
        for n, label, level, chip in (
                (7,"read-left","0","20226205"),(8,"read-right","0","20226205"),
                (9,"read-right-motor","d","00009270"),(10,"read-left-motor","2","00009270"),
                (11,"read-amps","1","1a742b74")):
            bus={7:1,8:2,9:4,10:8,11:4}[n]
            drive="0" if n<=8 else "2" if n==10 else "d"
            row=reference.replace("request=6",f"request={n}").replace("proto=2","proto=3").replace("echo=8","echo=0")
            row+=(f" supply={12 if n<=8 else 0} mv={3008 if n<=8 else 0} lines=3 drive={drive}"
                  f" level={level} mux={bus} gates={bus} device=0 txns={8 if n<=8 else 4}"
                  f" touched=1 retired=1 chip={chip} state={0 if n==11 else 2}")
            good=run(row,label)
            self.assertEqual((good.returncode,good.stdout.strip(),good.stderr.strip()),(0,row,f"kern.nxqup_start={n}"))
            for invalid in (row.replace("cfg=000000","cfg=100001"),
                            row.replace("lines=3","lines=2"),row.replace("retired=1","retired=0"),
                            row.replace(chip,"00000000"),row.replace("supply=12","supply=9") if n<=8
                            else row.replace(f"level={level}","level=f" if n==11 else "level=0")):
                self.assertNotEqual(run(invalid,label).returncode,0)
        self.assertEqual(run(row.replace("1a742b74","2b741a74"),"read-amps").returncode,0)
        self.assertNotEqual(run(row.replace("1a742b74","2b741a73"),"read-amps").returncode,0)
        self.assertNotEqual(run(row,"read-amps",uid="501").returncode,0)

    def test_board(self):
        self.build("nx729j_qup_board.cpp")

    def test_gates_and_loopback(self):
        self.build("nx729j_qup.cpp")

    def test_arm64(self):
        self.build("NxQupStart.cpp", arm=True)
