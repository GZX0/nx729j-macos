"""Test registration with cached fixtures and a fake sysctl, never a phone."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE = (ROOT / "scripts/nx729j-ucsi-register.sh").read_text(encoding="ascii")
WRITE = "-w kern.nxucsi_start=6"
STATUS = "-n kern.nxucsi_events kern.nxpan_rx"
SNAPSHOT = (STATUS + " kern.nxadsp_start kern.nxglink_start kern.nxucsi_start kern.nxpan kern.nxbat"
            " kern.nxucsi kern.nxpan kern.nxucsi_start kern.nxucsi_events")
PAN = "pan=listening wait=0 notices=0 confirmed=0 err=0"
RX = ("pan_rx=1 port0=0 early=0 foreign=0 legacy=0 invalid=0 other=0 last=none age_ms=4294967295 "
      "op=-1 type=0 bytes=0 port=-1 orientation=-1 mux=-1 svid=0000 pin=-1 hpd=-1 irq=-1")
RX1 = ("pan_rx=1 port0=1 early=0 foreign=0 legacy=0 invalid=0 other=0 last=port0 age_ms=5100 "
       "op=22 type=2 bytes=32 port=0 orientation=1 mux=2 svid=ff01 pin=5 hpd=1 irq=0")
BAT = "phase=6 percent=100 usb=1 details=1 status=1 uv=8746000 ua=0 decic=360"
BEFORE = ("events gen=1 basic=1 ports=0 enabled=0 indications=0 confirmed=0 "
          "last_gen=0 last_status=00000000 cci=20000000 reads=5 bells=0 busy=0 diagnostic=0")
AFTER = ("events gen=2 basic=1 ports=1 enabled=1 indications=1 confirmed=1 "
         "last_gen=2 last_status=402b5a44 cci=20000000 reads=9 bells=2 busy=0 diagnostic=0")
QUIET = ("events gen=2 basic=1 ports=1 enabled=1 indications=0 confirmed=0 "
         "last_gen=0 last_status=00000000 cci=20000000 reads=7 bells=0 busy=0 diagnostic=0")
PREV = "ucsi=expired gen=1 version=0110 err=0 window_ms=1500"
READY = "ucsi=ready gen=2 version=0110 status=402b0000 age_ms=124 window_ms=0"
MOCK = r"""
exec 3>&2
uname() { echo "$platform_name"; }
id() { echo "$uid_answer"; }
submitted=0
waited=0
sleep() {
    [ "$1" = 1 ] || exit 92
    waited=$((waited+1))
}
fake_sysctl() {
    echo "$*" >&3
    [ "$deny" != "$*" ] || return 1
    case "$*" in
        '-w kern.nxucsi_start=6')
            [ "$submitted" = 0 ] || exit 93
            submitted=1 ;;
        '-n kern.nxucsi_start')
            [ "$submitted" = 1 ] || exit 93
            if [ "$waited" -lt "$wait_for" ]; then echo 2; else printf '%s\n' "$reply"; fi ;;
        "$status_keys") printf '%s\n' "$pre" "$rx" ;;
        "$snapshot_keys")
            if [ "$submitted" = 0 ]; then
                printf '%s\n' "$pre" "$rx" "$adsp" "$glink" "$start" "$pan" "$battery" "$ucsi" \
                    "$end_pan" "$end_gate" "$end_pre"
            else
                printf '%s\n' "$post" "$rx" "$adsp" "$glink" "$reply" "$post_pan" "$post_bat" "$result" \
                    "$post_pan" "$reply" "$end_post"
            fi ;;
        *) echo unexpected >&3; exit 94 ;;
    esac
}
"""


@unittest.skipUnless(SHELL, "requires POSIX sh")
class UcsiRegisterTool(unittest.TestCase):
    def run_tool(self, *args, **changes):
        env = dict(platform_name="Darwin", uid_answer="0", pre=BEFORE, rx=RX, adsp="3", glink="3",
                   start="3", pan=PAN, battery=BAT, ucsi=PREV, post=AFTER, reply="3", wait_for="0",
                   post_bat="phase=1 percent=-1 usb=-1 details=0", result=READY,
                   deny="", status_keys=STATUS, snapshot_keys=SNAPSHOT)
        env.update(changes)
        for key, original in (("end_pre", "pre"), ("end_pan", "pan"), ("end_gate", "start"),
                              ("end_post", "post"), ("post_pan", "pan")):
            env.setdefault(key, env[original])
        source = SOURCE.replace("/usr/sbin/sysctl", "fake_sysctl")
        self.assertNotIn(" sysctl ", source)
        p = subprocess.run([SHELL, "-s", "--", *args], input=MOCK+source, env=dict(os.environ, **env),
                           capture_output=True, text=True, timeout=15)
        self.assertNotIn("unexpected", p.stderr)
        self.assertNotIn("UNVERIFIED", p.stderr+p.stdout)
        return p, [s for s in p.stderr.splitlines() if s.startswith("-w ")]

    def test_default_is_passive_and_registration_explicit(self):
        subprocess.run([SHELL, "-n"], input=SOURCE, check=True, text=True)
        self.assertEqual([line.split(" >", 1)[0] for line in SOURCE.splitlines() if "sysctl -w" in line],
                         ["/usr/sbin/sysctl " + WRITE])
        for args in ((), ("status",)):
            p, writes = self.run_tool(*args, uid_answer="501")
            self.assertEqual((p.returncode, writes, p.stdout), (0, [], BEFORE+"\n"+RX+"\n"))
            self.assertEqual(p.stderr.splitlines(), [STATUS])
        for args in (("",), ("register",), ("6",), ("staged-register", "again"), ("subscribe",)):
            p, writes = self.run_tool(*args)
            self.assertEqual((p.returncode, writes, p.stdout), (2, [], ""))

    def test_differentiate_confirmed_change_and_quiet_registration(self):
        v12 = READY.replace("0110", "0120")
        ready = "ucsi=ready gen=1 version=0120 status=202b5a44 age_ms=3999 window_ms=3500"
        for case in (dict(), dict(wait_for="3"), dict(result=READY.replace("402b0000", "402b5a44")),
                     dict(ucsi=ready, result=v12), dict(post=QUIET),
                     dict(rx=RX1, pan=PAN.replace("notices=0 confirmed=0", "notices=1 confirmed=1")),
                     dict(rx=RX1.replace("early=0", "early=1")),
                     dict(battery=BAT.replace("usb=1", "usb=0").replace("status=1", "status=2"))):
            with self.subTest(case=case):
                p, writes = self.run_tool("staged-register", **case)
                self.assertEqual((p.returncode, writes), (0, [WRITE]), p.stderr)
                post = case.get("post", AFTER)
                self.assertIn(post+"\n"+case.get("rx", RX)+"\n", p.stdout)
                self.assertIn("command_ack=1 connector_ack="+str(int(post != QUIET)), p.stdout)
                self.assertIn(case.get("result", READY).split()[3], p.stdout)
                self.assertIn("enumeration remain unverified", p.stdout)
                for key in ("data=", "path=", "usb2=", "usb3=", "percent="):
                    self.assertNotIn(key, p.stdout)

    def test_later_baseline_retains_basic_ack(self):
        for n in (6, 4294967294):
            pre = BEFORE.replace("gen=1 ", f"gen={n} ").replace("reads=5", "reads=3")
            post = AFTER.replace("gen=2 ", f"gen={n+1} ")
            p, writes = self.run_tool("staged-register", pre=pre, post=post,
                                      ucsi=PREV.replace("gen=1", f"gen={n}"),
                                      result=READY.replace("gen=2", f"gen={n+1}"))
            self.assertEqual((p.returncode, writes), (0, [WRITE]), p.stderr)
            self.assertIn(post, p.stdout)

    def test_second_port_event_needs_new_round_and_bell(self):
        post = AFTER.replace("indications=1 confirmed=1", "indications=2 confirmed=2").replace("reads=9", "reads=11")
        for row in (post, post.replace("reads=11", "reads=10"), post.replace("bells=2", "bells=0"),
                    post.replace("confirmed=2", "confirmed=1"), post.replace("20000000","20000002"),
                    post.replace("indications=2 confirmed=2","indications=3 confirmed=3").replace("reads=11","reads=13")):
            p, writes = self.run_tool("staged-register", post=row)
            self.assertEqual((p.returncode, writes), (int(row!=post), [WRITE]), p.stderr)
            if row==post:
                self.assertIn("connector_ack=2", p.stdout)

    def test_optional_capability_suffix(self):
        pre = BEFORE + " features=0000 am_count=0"
        post = AFTER + " features=0006 am_count=4"
        p, writes = self.run_tool("staged-register", pre=pre, post=post)
        self.assertEqual((p.returncode, writes), (0, [WRITE]), p.stderr)
        self.assertIn(post, p.stdout)
        for extra in (" features=0000", " features=0001 am_count=0", " features=0000 am_count=1",
                      " features=gggg am_count=0", " features=0000 am_count=256"):
            p, writes = self.run_tool("staged-register", pre=BEFORE + extra)
            self.assertEqual((p.returncode, writes), (1, []), p.stderr)

    def test_preflight_denies_another_session_or_outstanding_ack(self):
        bad = [dict(platform_name="Linux"), dict(uid_answer="501"), dict(deny=SNAPSHOT),
               dict(adsp="2"), dict(glink="4"), dict(start="1"), dict(start="03"), dict(end_gate="2"),
               dict(end_pre=AFTER), dict(end_pan=PAN.replace("wait=0", "wait=1")),
               dict(pre=AFTER), dict(pre=BEFORE+"\nUNVERIFIED"), dict(rx=RX+"\n"),
               dict(rx=RX.replace("early=0", "early=1")), dict(rx=RX.replace("pin=-1", "pin=64")),
               dict(pre=BEFORE.replace("gen=1", "gen=4294967295"), ucsi=PREV.replace("gen=1", "gen=4294967295"))]
        bad += [dict(pan=PAN.replace(a,b)) for a,b in (("listening", "off"), ("wait=0", "wait=1"),
                ("notices=0", "notices=1"), ("confirmed=0", "confirmed=1"), ("err=0", "err=2"))]
        bad += [dict(pre=BEFORE.replace(a,b)) for a,b in (("basic=1", "basic=0"), ("busy=0", "busy=1"),
                ("ports=0", "ports=1"), ("indications=0", "indications=1"), ("reads=5", "reads=4"),
                ("diagnostic=0", "diagnostic=1"), ("20000000", "20000002"), ("last_gen=0", "last_gen=1"),
                ("bells=0", "bells=4294967296"), ("enabled=0", "enabled=1"))]
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.run_tool("staged-register", **case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [], ""), p.stderr)

    def test_invalid_battery_and_window(self):
        bad = [dict(battery=BAT.replace(a,b)) for a,b in (("phase=6","phase=8"), ("100", "101"),
               ("details=1", "details=0"), ("usb=1","usb=0"), ("ua=0", "ua=-1000"),
               ("8746000","999"), ("360", "2147483647"), ("status=1","status=0"))]
        bad += [dict(ucsi=PREV.replace(a,b)) for a,b in (("gen=1","gen=0"), ("gen=1","gen=2"),
                ("0110","0100"), ("err=0","err=2"), ("1500","1499"), ("1500","5001"),
                ("1500","1500 diagnostic=1"), ("expired","pending"))]
        bad += [dict(ucsi=READY.replace("gen=2", "gen=1").replace("124", "4000").replace("ms=0", "ms=3000"))]
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.run_tool("staged-register", **case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [], ""), p.stderr)

    def test_lost_reply_or_bad_evidence_never_replays(self):
        bad = [dict(deny=WRITE), dict(deny="-n kern.nxucsi_start"), dict(wait_for="8"),
               dict(end_post=BEFORE), dict(post_pan=PAN.replace("wait=0", "wait=1")),
               dict(post=BEFORE, result=PREV), dict(post=AFTER+"\nUNVERIFIED")]
        bad += [dict(reply=g) for g in ("0","1","4","03","3\n3")]
        bad += [dict(result=READY.replace(a,b)) for a,b in (("gen=2", "gen=1"), ("0110", "0120"),
                ("124", "4000"), ("402b0000", "UNVERIFIED"), ("ready", "expired"))]
        bad += [dict(post=AFTER.replace(a,b)) for a,b in (("gen=2 ", "gen=3 "), ("ports=1","ports=2"),
                ("enabled=1","enabled=0"), ("confirmed=1","confirmed=0"), ("last_gen=2","last_gen=1"),
                ("402b5a44","402bda44"), ("20000000","00000000"), ("reads=9","reads=8"),
                ("busy=0","busy=1"), ("diagnostic=0","diagnostic=1"))]
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.run_tool("staged-register", **case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [WRITE], ""), p.stderr)
                self.assertIn("No retry sent", p.stderr)
