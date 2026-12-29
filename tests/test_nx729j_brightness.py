"""Exercise the desktop tool without macOS, elevation or a real panel."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
BUILD = runpy.run_path(str(ROOT / "scripts/nx729j-brightness.py"))
SOURCE = (ROOT / "scripts/nx729j-hardware.sh").read_text(encoding="utf-8")


class Brightness(unittest.TestCase):
    def test_fixed_commands(self):
        body = BUILD["controller"](SOURCE)
        app = BUILD["apple_script"](body)
        self.assertNotIn("kern.nxprobe=2", app)
        self.assertNotIn("kern.nxbat", app)
        self.assertNotIn("password", app.lower())
        self.assertIn("quoted form of programText", app)
        self.assertIn("with administrator privileges", app)
        with self.assertRaises(ValueError):
            BUILD["controller"](SOURCE.replace("panel_values()", "changed()"))

    @unittest.skipUnless(SHELL, "requires sh")
    def test_first_adjust_and_failure(self):
        mock = r"""
id() { echo 0; }
uname() { echo Darwin; }
sysctl() {
    case "$2" in
        kern.nxprobe=1) [ "$mode" != busy ] ;;
        kern.nxinput) echo "display off=0 validated=6 copy=5 blank=1 retired=6 transfers=6 err=0" ;;
        kern.nxpanel)
            start="DSI0 gate=ready stopped=0 rc=0"
            end="stat=0 tpg=0 ack=0 timeout=0 phase=idle txn=0"
            if [ "$mode" = floor ]; then
                echo "$start base=2048 verified=1920 packets=53 writes=6 rx=22/4 $end cmd=a0060052 fired=1 target=1920 observed=1920 first=1952 delayed=1920 retries=6"
            elif [ -f restored ]; then
                echo "$start base=2048 verified=2048 packets=21 writes=2 rx=22/4 $end cmd=a0060052 fired=1 target=2048 observed=2048 first=2016 delayed=2048 retries=2"
            elif [ -f written ]; then
                value=2016
                if [ "$mode" = stale ]; then value=2048; fi
                echo "$start base=2048 verified=$value packets=13 writes=1 rx=22/4 $end cmd=a0060052 fired=1 target=2016 observed=2016 first=2048 delayed=2016 retries=1"
            elif [ -f captured ]; then
                echo "$start base=2048 verified=2048 packets=5 writes=0 rx=22/4 $end cmd=a0060052 fired=1 target=na observed=2048 first=na delayed=na retries=0"
            else
                echo "$start base=0 verified=0 packets=0 writes=0 rx=0/0 $end cmd=0 fired=0 target=na observed=na first=na delayed=na retries=0"
            fi ;;
        kern.nxbright=0)
            if [ -f written ]; then echo restore >>trace; : >restored
            else echo read >>trace; : >captured; fi ;;
        kern.nxbright_delta) if [ "$mode" = missing ]; then return 1; fi; echo 0 ;;
        kern.nxbright_delta=-32) echo write >>trace; : >written ;;
        kern.nxbright_delta=32) echo restore >>trace; : >restored ;;
        *) exit 81 ;;
    esac
}
"""
        for mode, action, trace, result in (
            ("ok", "down", ["read", "write"], "2016 / 2048"),
            ("ok", "restore", ["read"], "2048 / 2048"),
            ("stale", "down", ["read", "write"], ""),
            ("busy", "down", [], ""),
            ("missing", "down", ["read"], ""),
            ("resume", "up", ["restore"], "2048 / 2048"),
            ("resume", "restore", ["restore"], "2048 / 2048"),
            ("floor", "down", [], "limit"),
            ("ok", "up", ["read"], "limit"),
            ("ok", "other", [], ""),
        ):
            with self.subTest(mode=mode, action=action), tempfile.TemporaryDirectory(dir=ROOT) as root:
                file = Path(root) / "test.sh"
                log = Path(root) / "trace"
                if mode == "resume":
                    (Path(root) / "written").touch()
                file.write_bytes((mock + BUILD["controller"](SOURCE)).encode())
                run = subprocess.run([SHELL, str(file), action], cwd=root, text=True, timeout=15,
                                     env=dict(os.environ, mode=mode), capture_output=True)
                self.assertEqual(run.returncode == 0, bool(result), run.stderr)
                self.assertEqual(run.stdout.strip(), result)
                self.assertEqual(log.read_text().splitlines() if log.exists() else [], trace)
