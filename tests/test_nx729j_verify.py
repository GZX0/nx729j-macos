"""One SSH snapshot must remain unprivileged, read-only and bounded."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
MOCK = r"""
uname() { echo Darwin; }
id() { echo 501; }
sysctl() {
    [ "$1" = -n ] && [ "$#" = 2 ] || { echo forbidden; exit 98; }
    case "$2" in
        kern.rm8) echo "$board"; echo private ;;
        kern.wcn) echo "dma=2 st=17 ep=110717cb bar=4 mhi=21 nw=4 err=0 scans=3 bss=8 frames=800"; echo private ;;
        kern.nxinput) printf 'touch err=0\nkeys err=0\ndisplay off=1\npower down=3 up=3\nprivate\n' ;;
        kern.nxbat) echo "phase=0 percent=-1 usb=-1 details=0" ;;
        kern.nxalt) echo 'alt=offline port=0 events=0' ;;
        kern.nxucsi) echo 'ucsi=offline gen=0 version=0000 err=0 window_ms=0' ;;
        kern.nxcache)
            if [ "$mode" = old ]; then return 1; fi
            n=37; panel=8109; port=153
            if [ "$mode" = wrap ]; then n=18446744073709551614; fi
            if [ -f .cache ]; then
                case "$mode" in
                    stale) n=38 ;;
                    wrap) n=18446744073709551615 ;;
                    missing) return 1 ;;
                    changed) port=na ;;
                    drift) port=155 ;;
                    backward) panel=8108 ;;
                    rounded) panel=8110 ;;
                esac
            fi
            if [ "$mode" = malformed ]; then port=099; fi
            if [ "$mode" = absent ]; then panel=na; fi
            : > .cache
            echo "cache=1 gen=$n age_ms=$panel/$port/109/30/312/7/53/na/na/na/17/16/na/na/na/na/na/na" ;;
        kern.nxtypec) echo 'typec st=2 data=unknown' ;;
        kern.nxtemp)
            cpu=527
            if [ "$mode" = bad ]; then cpu=2201; fi
            echo "TSENS st=ok units=dC cpu=$cpu gpu=412 cpu0_2=432 cpu3_6=527 cpu7=448 ddr=400 mapped=7 ready=7 valid=ffff/ffff/1ff enabled=ffff/ffff/1ff alarm=0/0/0 v=20080000/20080000/20080000 cpu0=432 fan_curve=0/0 applied=0 zones=408,440,436,467,451,436,440,487,527,499,487,459,471,448,436,440/396,432,420,424,388,388,372,384,408,400,380,376,384,376,384,376/400,412,392,404,396,404,404,396,404"
            echo private ;;
        kern.nxadsp_start) echo 4; echo private ;;
        kern.nxglink_start) echo "3 private" ;;
        kern.nxsensors) echo 'sensors=offline sent=0 err=0 window_ms=0' ;;
        kern.nxdpsw) echo 'DPSW st=changed applied=0' ;;
        kern.nxpanel) echo 'DSI0 gate=ready stopped=0 rc=16 verified=1735 writes=25 cmd=private phase=admit fired=0 retries=24 edges=2' ;;
        kern.nxbt) echo 'bt: state=done transport=2 files=46 check=0 errno=0 radio=untouched'; echo private ;;
        *) return 1 ;;
    esac
}
ioreg() {
    case "$*" in
        *AppleARMBacklight*-l) printf '"NXPanelError" = 16\n"NXPanelDeferrals" = 2\n"Serial" = "private"\n' ;;
        *AppleARMBacklight*) echo '  +-o AppleARMBacklight  <class Test, id 1>' ;;
        *IOAudioDevice*) return 1 ;;
        *AppleUSBXHCI*) echo 'invalid output' ;;
        *) return 0 ;;
    esac
}
pmset() { printf 'displaysleep 10\nprivate\n'; }
launchctl() { [ "$*" = "print gui/501/local.nx729j.displaykey" ] || exit 98; printf 'state = running\nprivate\n'; }
"""


@unittest.skipUnless(SH, "requires POSIX shell")
class Snapshot(unittest.TestCase):
    def run_fixture(self, board, *args, mode="ok"):
        script = (ROOT / "scripts/nx729j-verify.sh").read_text(encoding="utf-8")
        self.assertNotRegex(script, r"\bsudo\b|sysctl\s+-w|kern\.nxprobe|kickstart")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            f = Path(tmp) / "capture.sh"
            f.write_bytes((MOCK + script).encode())
            return subprocess.run([SH, str(f), *args], cwd=tmp, capture_output=True, text=True, timeout=20,
                                  env=dict(os.environ, board=board, mode=mode))

    def test_cached_only(self):
        p = self.run_fixture("NX729J data writes=9 errors=0 read_errors=0")
        self.assertEqual(p.returncode, 0, p.stderr)
        for part in ("wcn dma=2", "percent=-1", "displaysleep_min=10", "displaykey=running",
                     "nodes AppleARMBacklight 1", "nodes IOAudioDevice unavailable", "nodes NxPowerSource 0",
                     "nodes AppleUSBXHCI unavailable", "cached nxalt alt=offline", "cached nxucsi ucsi=offline",
                     "cached nxdpsw DPSW st=changed applied=0 age_ms=16",
                     "cached nxtypec typec st=2 data=unknown age_ms=153",
                     "state nxadsp_start 4", "cached nxsensors sensors=offline",
                     "cached nxtemp TSENS st=ok units=dC cpu=527 gpu=412 ddr=400 valid=ffff/ffff/1ff alarm=0/0/0 age_ms=109",
                     'panel "NXPanelDeferrals" 2', 'panel "NXPanelError" 16', "cached nxbt bt: state=done",
                     "cached nxpanel DSI0 stopped=0 rc=16 verified=1735 writes=25", "retries=24 edges=2 age_ms=8109"):
            self.assertIn(part, p.stdout)
        self.assertNotRegex(p.stdout + p.stderr, "private|forbidden|incomplete|zones=|nxglink_start")

    def test_cache_version_and_bounds(self):
        for mode in ("old", "bad", "stale"):
            with self.subTest(mode=mode):
                p = self.run_fixture("NX729J data writes=9 errors=0 read_errors=0", mode=mode)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual("age_ms=unknown" in p.stdout, mode == "old")
                self.assertEqual("cache changed" in p.stdout, mode == "stale")
                self.assertEqual("cached nxtemp" in p.stdout, mode == "old")

    def test_no_other_target_or_commands(self):
        self.assertEqual(self.run_fixture("unknown").returncode, 1)
        self.assertEqual(self.run_fixture("unknown", "probe").returncode, 2)

    def test_never_emit_mixed_manual_records(self):
        board = "NX729J data writes=9 errors=0 read_errors=0"
        p = self.run_fixture(board, mode="rounded")
        self.assertIn("edges=2 age_ms=8110", p.stdout)
        for mode in ("stale", "wrap", "missing", "changed", "drift", "backward", "malformed", "absent"):
            with self.subTest(mode=mode):
                p = self.run_fixture(board, mode=mode)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("manual observations withheld", p.stdout)
                self.assertIn("state nxadsp_start 4", p.stdout)
                self.assertNotRegex(p.stdout, r"cached nx(panel|typec|temp|dpsw|bt)\b")
