"""Exercise the NX729J display-key helper without changing the real display."""
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "scripts/nx729j-display-key.c"
CC = os.environ.get("CC") or shutil.which("zig") or shutil.which("cc")
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)


@unittest.skipUnless(SHELL, "requires sh")
class DisplayKeyLogin(unittest.TestCase):
    def test_login_job(self):
        tool = (ROOT / "scripts/nx729j-login-key.sh").read_text(encoding="utf-8")
        job = plistlib.loads(tool.split("<<'PLIST'\n", 1)[1].split("\nPLIST", 1)[0].encode())
        self.assertNotIn("KeepAlive", job)
        self.assertNotIn("UserName", job)
        self.assertEqual(job["LimitLoadToSessionType"], "Aqua")
        self.assertTrue(job["RunAtLoad"])
        self.assertEqual(job["Label"], "local.nx729j.displaykey")
        self.assertEqual(job["ProgramArguments"], ["/bin/sh", "-c",
            'exec "$HOME/Library/Application Support/NX729J/DisplayKey/nx729j-display-key"'])
        subprocess.run([SHELL, "-n"], input=tool, text=True, check=True)

    def test_install_guards_and_rollback(self):
        fake = """
id() { echo 501; }
uname() { echo Darwin; }
stat() { echo "$OWNER"; }
plutil() { return 0; }
launchctl() {
    case "$1 $2" in
        "print gui/501") return 0 ;;
        "print gui/501/local.nx729j.displaykey") return 1 ;;
        "bootstrap gui/501") [ "$LOAD" = ok ] ;;
        *) exit 90 ;;
    esac
}
HOME=$(pwd)/private
"""
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            base = Path(folder)
            tool = (ROOT / "scripts/nx729j-login-key.sh").read_text(encoding="utf-8")
            (base / "installer.sh").write_text(fake + tool, encoding="utf8", newline="\n")
            binary = base / "nx729j-display-key"
            binary.write_text('#!/bin/sh\n[ "$1" = --check ] || exit 99\necho "kern.nxtaps=$MODE"\n',
                              encoding="utf8", newline="\n")
            binary.chmod(0o700)
            job = base / "private/Library/LaunchAgents/local.nx729j.displaykey.plist"
            target = base / "private/Library/Application Support/NX729J/DisplayKey"

            def invoke(action, mode="supported", owner="501", load="ok", result=1):
                run = subprocess.run([SHELL, "./installer.sh", action], cwd=base, timeout=15,
                                     env=dict(os.environ, MODE=mode, OWNER=owner, LOAD=load),
                                     capture_output=True, text=True)
                self.assertEqual(run.returncode, result, run.stderr)
            invoke("install", mode="unsupported")
            invoke("install", owner="502")
            self.assertFalse(job.exists() or target.exists())
            invoke("install", load="failed")
            self.assertFalse(job.exists() or target.exists())
            invoke("install", result=0)
            self.assertTrue(job.samefile(target / "job.plist"))
            invoke("install")
            invoke("remove", result=0)
            self.assertFalse(job.exists() or target.exists())


@unittest.skipUnless(CC, "requires a C11 compiler")
class DisplayKey(unittest.TestCase):
    def test_console(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            path = Path(folder)
            source = SOURCE.read_text(encoding="ascii")
            (path / "DisplayKey.inc").write_text(source[source.index("#define NODE "):], encoding="ascii")
            zig = Path(CC).stem == "zig"
            compiler = [CC, "cc"] if zig else [CC]
            flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-O2"]
            exe = path / ("host.exe" if os.name == "nt" else "host")
            subprocess.run([*compiler, *flags, "-I", path, ROOT / "tests/nx729j_display_key.c",
                            "-o", exe], cwd=path, check=True)
            run = subprocess.run([exe], cwd=path, timeout=10, check=True, capture_output=True, text=True)
            self.assertEqual(run.stdout.splitlines(), ["kern.nxtaps=unsupported", "kern.nxtaps=supported"])
            if zig:
                binary = path / "nx729j-display-key"
                subprocess.run([*compiler, *flags, "-target", "aarch64-macos", SOURCE, "-o", binary],
                               cwd=path, check=True)
                data = binary.read_bytes()
                self.assertEqual(struct.unpack_from("<II", data), (0xfeedfacf, 0x0100000c))
                self.assertIn(b"/usr/lib/libSystem.B.dylib", data)
                off = 32
                for _ in range(struct.unpack_from("<I", data, 16)[0]):
                    cmd, size = struct.unpack_from("<II", data, off)
                    if cmd == 0x1d:  # LC_CODE_SIGNATURE
                        start, length = struct.unpack_from("<II", data, off + 8)
                        self.assertGreater(length, 0)
                        self.assertLessEqual(start + length, len(data))
                        break
                    off += size
                else:
                    self.fail("missing Mach-O code signature")
