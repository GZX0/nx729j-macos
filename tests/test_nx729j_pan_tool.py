"""Read-only PAN status and a single explicit subscription, entirely mocked."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "scripts/nx729j-pan.sh").read_text(encoding="utf8")
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
OFF = "pan=off wait=0 notices=0 confirmed=0 err=0"
LISTEN = OFF.replace("off", "listening")
WAIT = LISTEN.replace("wait=0 notices=0", "wait=1 notices=1")
ACK = LISTEN.replace("notices=0 confirmed=0", "notices=1 confirmed=1")
PENDING = OFF.replace("off", "pending")
ENABLING = WAIT.replace("listening", "enabling")
FAILED = OFF.replace("off", "failed").replace("err=0", "err=2")
EMPTY = "alt=no-events port=0 events=0"
DP = ("alt=dp port=0 events=1 age_ms=100 orientation=reverse svid=ff01 mux=3 pin=4 hpd=1 irq_event=1 "
      "dp_mux_lanes=2 aux_target=reverse gate=hpd gen=2 qmp_plan=usb3-dp2 usb_data=host qmp_gen=2 applied=0")
USB = ("alt=usb port=0 events=3 age_ms=0 orientation=normal svid=0000 mux=1 pin=0 hpd=0 irq_event=0 "
       "dp_mux_lanes=0 aux_target=isolated gate=no-dp gen=0 qmp_plan=usb3 usb_data=device qmp_gen=5 applied=0")
BAT = "phase=6 percent=51 usb=1 details=1 status=1 uv=8107000 ua=1235000 decic=384"
READY = "ucsi=ready gen=1 version=0110 status=20290000 age_ms=12 window_ms=2000"
EXPIRED = "ucsi=expired gen=5 version=0120 err=0 window_ms=1501"
ENABLE = "-w kern.nxpan_enable=1"


@unittest.skipUnless(SHELL, "requires POSIX sh")
class PanTool(unittest.TestCase):
    def run_tool(self, *args, **changes):
        # Capture mock calls separately from the real script's stderr.
        # No script is copied to disk and no platform sysctl is invoked.
        mock = r"""
exec 3>&2
uname() { echo "$platform_name"; }
id() { echo "$uid_answer"; }
stage=off
sleep() {
    [ "$1" = 1 ] || exit 92
    echo wait >&3
    case "$stage" in first) stage=second ;; second) stage=third ;; *) stage=last ;; esac
}
fake_sysctl() {
    echo "$*" >&3
    [ "$#" = 2 ] && [ "$deny" != "$2" ] || return 1
    case "$*" in
        '-n kern.nxpan')
            case "$stage" in
                off) row=$initial ;; first) row=$first ;; second) row=$second ;;
                third) row=$third ;; last) row=$last ;;
            esac ;;
        '-n kern.nxalt') if [ "$stage" = off ]; then row=$alt_row; else row=$final_alt; fi ;;
        '-n kern.nxadsp_start') row=$adsp ;;
        '-n kern.nxglink_start') row=$glink ;;
        '-n kern.nxucsi_start') row=$gate ;;
        '-n kern.nxbat') row=$battery ;;
        '-n kern.nxucsi') row=$port ;;
        '-w kern.nxpan_enable=1') stage=first; return 0 ;;
        *) echo unexpected >&3; exit 94 ;;
    esac
    printf '%s\n' "$row"
}
"""
        env = dict(platform_name="Darwin", uid_answer="0", initial=OFF, first=LISTEN, second=LISTEN,
                   third=LISTEN, last=LISTEN, alt_row=EMPTY, final_alt=EMPTY, adsp="3", glink="3",
                   gate="3", battery=BAT, port=READY, deny="")
        env.update(changes)
        source = SOURCE.replace("/usr/sbin/sysctl", "fake_sysctl")
        self.assertNotIn(" sysctl ", source)
        p = subprocess.run([SHELL, "-s", "--", *args], input=mock + source, env=dict(os.environ, **env),
                           text=True, capture_output=True, timeout=15)
        self.assertNotIn("unexpected", p.stderr)
        self.assertNotIn("UNVERIFIED", p.stdout + p.stderr)
        return p, [s for s in p.stderr.splitlines() if s.startswith("-w ")]

    def test_default_cache_only(self):
        subprocess.run([SHELL, "-n"], input=SOURCE, check=True, text=True)
        self.assertEqual([s.split(" >", 1)[0] for s in SOURCE.splitlines() if "sysctl -w" in s],
                         ["/usr/sbin/sysctl " + ENABLE])
        for args in ((), ("status",)):
            p, writes = self.run_tool(*args, uid_answer="501", deny="kern.nxbat")
            self.assertEqual((p.returncode, writes), (0, []), p.stderr)
            self.assertEqual(p.stderr.splitlines(), ["-n kern.nxpan", "-n kern.nxalt"])
            self.assertEqual(p.stdout, OFF+"\n"+EMPTY+"\n")
        for args in (("enable",), ("",), ("subscribe", "again")):
            p, writes = self.run_tool(*args)
            self.assertEqual((p.returncode, writes), (2, []))

    def test_cache_shapes(self):
        dp4 = DP.replace("mux=3 pin=4", "mux=2 pin=5").replace("lanes=2", "lanes=4").replace("usb3-dp2", "dp4")
        low = dp4.replace("alt=dp ", "alt=dp-hpd-low ").replace("hpd=1 irq_event=1", "hpd=0 irq_event=0")
        low = low.replace("gate=hpd ", "gate=hpd-low ")
        unconfirmed = DP.split("aux_target=")[0] + (
            "aux_target=unknown gate=ack gen=0 qmp_plan=none usb_data=none qmp_gen=0 applied=0")
        for pan, alt in [(OFF.replace("off", "offline"), "alt=offline port=0 events=5"),
                         (FAILED, "alt=invalid port=0 events=9 age_ms=29999 reason=change"),
                         (ENABLING, "alt=expired port=0 events=1"), (WAIT, unconfirmed),
                         (ACK, DP), (ACK, low), (ACK, USB)]:
            with self.subTest(alt=alt):
                p, writes = self.run_tool("status", initial=pan, alt_row=alt)
                self.assertEqual((p.returncode, writes), (0, []), p.stderr)
                self.assertEqual(p.stdout, pan+"\n"+alt+"\n")

    def test_cache_validation(self):
        bad = [dict(initial=x) for x in (OFF+"\n", OFF+" UNVERIFIED", OFF.replace("off", "unknown"),
               OFF.replace("wait=0", "wait=1"), FAILED.replace("err=2", "err=0"),
               LISTEN.replace("confirmed=0", "confirmed=1"), WAIT.replace("notices=1", "notices=9"),
               WAIT.replace("notices=1", "notices=4294967296"))]
        bad += [dict(alt_row=x) for x in (EMPTY+"\nUNVERIFIED", EMPTY+" ", EMPTY.replace("events=0", "events=1"),
                "alt=invalid port=0 events=1 age_ms=100 reason=UNVERIFIED", DP+" applied=0")]
        bad += [dict(alt_row=DP.replace(a, b)) for a, b in (
            ("port=0", "port=1"), ("100", "30000"), ("mux=3", "mux=4"), ("pin=4", "pin=5"),
            ("ff01", "ff00"), ("hpd=1", "hpd=0"), ("aux_target=reverse", "aux_target=normal"),
            ("lanes=2", "lanes=4"), ("qmp_gen=2", "qmp_gen=3"), ("applied=0", "applied=1"))]
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.run_tool("status", **case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [], ""), p.stderr)

    def test_one_enable_and_receipt(self):
        for case in (dict(), dict(port=EXPIRED), dict(first=PENDING, second=ENABLING, third=WAIT, last=ACK, final_alt=DP),
                     dict(port=READY.replace("0110", "0120").replace("age_ms=12", "age_ms=3999")),
                     dict(battery=BAT.replace("usb=1", "usb=0").replace("status=1", "status=2").replace("ua=", "ua=-"))):
            with self.subTest(case=case):
                p, writes = self.run_tool("subscribe", **case)
                self.assertEqual((p.returncode, writes), (0, [ENABLE]), p.stderr)
                self.assertIn("subscription confirmed", p.stdout)
                self.assertIn("staged-sample manually", p.stdout)
                self.assertNotIn(BAT, p.stdout)
                if "final_alt" in case:
                    self.assertIn(ACK+"\n"+DP, p.stdout)

    def test_no_write_on_incomplete_or_unsafe_session(self):
        cases = [dict(platform_name="Linux"), dict(uid_answer="501"), dict(initial=LISTEN), dict(initial=FAILED),
                 dict(initial=PENDING), dict(alt_row="alt=offline port=0 events=0"),
                 dict(adsp="2"), dict(glink="4"), dict(gate="1"), dict(gate="3\n3"), dict(gate="03")]
        cases.extend(dict(deny="kern."+key) for key in
                     ("nxpan", "nxalt", "nxadsp_start", "nxglink_start", "nxucsi_start", "nxbat", "nxucsi"))
        cases += [dict(battery=BAT.replace(a, b)) for a,b in (
            ("phase=6", "phase=8"), ("51", "101"), ("details=1", "details=0"), ("usb=1", "usb=0"),
            ("status=1", "status=0"), ("ua=", "ua=-"), ("8107000", "999"), ("384", "2147483647"))]
        cases += [dict(port=x) for x in (READY+" diagnostic=1", READY+"\nUNVERIFIED", READY.replace("2000", "1500"),
                  READY.replace("0110", "0100"), READY.replace("gen=1", "gen=0"), READY.replace("age_ms=12", "age_ms=4000"),
                  READY.replace("20290000", "ab"), EXPIRED.replace("1501", "5001"), EXPIRED.replace("err=0", "err=2"),
                  EXPIRED.replace("expired", "idle"), EXPIRED.replace("expired", "failed"), EXPIRED+" diagnostic=1")]
        for case in cases:
            with self.subTest(case=case):
                p, writes = self.run_tool("subscribe", **case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [], ""), p.stderr)

    def test_no_retry_after_write(self):
        for case in (dict(deny="kern.nxpan_enable=1"), dict(first=FAILED), dict(first=OFF),
                     dict(first=ENABLING, second=PENDING), dict(first=LISTEN+" UNVERIFIED"),
                     dict(first=WAIT, second=WAIT, third=WAIT, last=WAIT), dict(final_alt=EMPTY+" UNVERIFIED"),
                     dict(first=PENDING, second=PENDING, third=PENDING, last=PENDING)):
            with self.subTest(case=case):
                p, writes = self.run_tool("subscribe", **case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [ENABLE], ""), p.stderr)
                self.assertLessEqual(p.stderr.count("wait\n"), 6)
