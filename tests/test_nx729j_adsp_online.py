"""Run the POSIX operator against a fake sysctl. Never use the host controller."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHELL = shutil.which("sh") or shutil.which("sh", path="C:/Program Files/Git/bin")
SCRIPT = (ROOT / "scripts/nx729j-adsp-online.sh").read_text(encoding="utf-8")
MOCK = r"""
uname() { echo Darwin; }
id() { echo "$USER_ID"; }
sleep() { echo "wait $*" >>"$TRACE"; [ "$INTERRUPTED" = no ]; }
ctrl() {
    case "$*" in
        '-n kern.nxipcc_claim '*)
            if [ "$CHANGED" = yes ] && [ -s "$TRACE" ]; then echo 4; return; fi
            printf '%s\n' "$STAGES" | fold -w1 ;;
        '-n kern.nxload') [ -n "$CACHE" ] || return 1; echo "$CACHE";;
        '-n kern.nxpdc6') printf '%s\n' "$PDC" ;;
        '-w kern.nxprobe=7') echo probe >>"$TRACE" ;;
        '-w kern.nxadsp_start='[12]) echo "$2" >>"$TRACE"; [ "$ERROR" = no ] ;;
        *) echo unexpected >>"$TRACE"; return 1 ;;
    esac
}
"""
PDC = ("PDC6 masked=1 type_bits=6 enable_bit=1 wdog=71 spis=47 gpios=96 direct=1 spi_ones=2/7 "
       "smem=0 change=0 slave=absent veto=0 spi486=edge layout=1 bank_idle=0 guard=1 missing=0 block=none applied=0")


@unittest.skipUnless(SHELL, "requires sh")
class Online(unittest.TestCase):
    def run_mock(self, *args, **updates):
        with tempfile.TemporaryDirectory() as d:
            tr = Path(d) / "trace"
            env = dict(os.environ, USER_ID="0", TRACE=tr.as_posix(), STAGES="2222210040", PDC=PDC,
                       CACHE="load v=2 mode=0 receipt=none", CHANGED="no", ERROR="no", INTERRUPTED="no")
            env.update(updates)
            code = MOCK + SCRIPT.replace("/usr/sbin/sysctl", "ctrl")
            p = subprocess.run([SHELL, "-s", "--", *args], input=code, text=True, capture_output=True,
                               env=env, timeout=12, check=False)
            self.assertNotIn("private", p.stdout + p.stderr)
            return p.returncode, p.stdout, tr.read_text().splitlines() if tr.exists() else []

    def test_old_or_finished_is_read_only(self):
        self.assertEqual(self.run_mock(STAGES="2222244430", CACHE=""),
                         (0, "stages=2222244430 policy=unavailable\n", []))
        self.assertEqual(self.run_mock("status"), (0, "stages=2222210040 policy=selectable\n", []))
        for kv in ({"USER_ID":"501"}, {"CACHE":""}, {"STAGES":"2222244430"}, {"STAGES":"2222220030"},
                   {"STAGES":"2222210040x"}, {"CACHE":"load v=2 mode=0 receipt=none\nprivate"},
                   {"CACHE":"load v=2 mode=2 receipt=none"}, {"STAGES":"0000000010"}):
            rc, _, writes = self.run_mock("adaptive", **kv)
            self.assertNotEqual(rc, 0)
            self.assertEqual(writes, [])

    def test_explicit_choice_and_no_retry(self):
        for mode, number in (("standard", 1), ("adaptive", 2)):
            for error in ("yes", "no"):
                rc, out, writes = self.run_mock(mode, ERROR=error)
                self.assertEqual(rc, int(error == "yes"))
                self.assertEqual(writes, ["probe", "wait 1", "kern.nxadsp_start=" + str(number)])
                self.assertEqual("submitted=1" in out, error == "no")
        for kv in ({"CHANGED":"yes"}, {"INTERRUPTED":"yes"}):
            rc, _, writes = self.run_mock("adaptive", **kv)
            self.assertNotEqual(rc, 0)
            self.assertEqual(writes, ["probe", "wait 1"])
        for kv in ({"PDC":PDC.replace("edge","ones")}, {"PDC":PDC+" private"}):
            rc, _, writes = self.run_mock("adaptive", **kv)
            self.assertNotEqual(rc, 0)
            self.assertEqual(writes, ["probe"])
        for args in (("2",), ("standard","adaptive"), ("adaptive;true",)):
            self.assertEqual(self.run_mock(*args), (2, "", []))
