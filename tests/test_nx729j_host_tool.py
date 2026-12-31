"""Drive the powered-hub script against isolated staged sysctl fixtures."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE = (ROOT / "scripts/nx729j-host.sh").read_text(encoding="ascii")
WRITES = ["-w kern.nxucsi_start=1", "-w kern.nxusbinput_query=1", "-w kern.nxhost_start=3"]
STATUS = "-n kern.nxhost kern.nxucsi_events kern.nxucsi kern.nxusbinput kern.nxpan"
SNAP = ("-n kern.nxhost kern.nxadsp_start kern.nxglink_start kern.nxucsi_events kern.nxucsi_start"
        " kern.nxpan kern.nxbat kern.nxucsi kern.nxusbinput kern.nxpan kern.nxucsi_start kern.nxucsi_events")
IDLE = ("host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 "
        "value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0")
HUB = ("host=hub gen=3 step=hub input=1 rail=2 page=000 dma=2 pinned=1 phy=6 err=0 reg=00000000 "
       "value=00000000 writes=9 repeater=2 xhc=12 result=15 completions=7 halted=1 mbps=480 config=1")
PAN = "pan=listening wait=0 notices=0 confirmed=0 err=0"
BAT = "phase=6 percent=99 usb=1 details=1 status=1 uv=8640000 ua=0 decic=320"
EVENTS = ("events gen=2 basic=1 ports=1 enabled=1 indications=0 confirmed=0 last_gen=0 last_status=00000000"
          " cci=20000000 reads=7 bells=0 busy=0 diagnostic=0 features=0012 am_count=1")
AFTER = EVENTS.replace("gen=2", "gen=3").replace("reads=7", "reads=3")
ACK = AFTER.replace("indications=0 confirmed=0 last_gen=0 last_status=00000000",
                    "indications=1 confirmed=1 last_gen=3 last_status=402b5a44").replace("reads=3", "reads=5")
PREV = "ucsi=expired gen=2 version=0110 err=0 window_ms=3000"
GET = "ucsi=ready gen=3 version=0110 status=402b0000 age_ms=100 window_ms=2800"
CHECK = GET.replace("age_ms=100", "age_ms=300")
INPUT = "usb_input=idle gen=0 err=0 window_ms=2900"
PAIR = "usb_input=ready gen=1 uv=5010000 ua=0 age_ms=12 window_ms=2400"

MOCK = r"""
exec 3>&2
id() { echo "$user_id"; }
uname() { echo "$platform_name"; }
stage=0
waited=0
fixed_gate=$gate
sleep() {
    case "$1" in 1|0.10) ;; *) echo unexpected >&3; exit 93 ;; esac
    waited=$((waited+1))
}
fake_sysctl() {
    echo "$*" >&3
    [ "$*" != "$deny" ] || return 1
    case "$*" in
        "$status_keys") printf '%s\n' "$host" "$pre" "$prev" "$in0" "$pan" ;;
        '-n kern.nxbat')
            if [ "$waited" -lt "$refresh" ]; then echo 'phase=1 percent=-1 usb=-1 details=0'
            else echo "$bat"; fi ;;
        "$snap_keys")
            case "$stage" in
                0) events=$pre; end=$pre_end; port=$prev; input=$in0 ;;
                1) events=$after; end=$after_end; port=$get; input=$in1 ;;
                2) events=$later; end=$later_end; port=$check; input=$pair ;;
                *) echo unexpected >&3; exit 94 ;;
            esac
            printf '%s\n' "$host" "$adsp" "$glink" "$events" "$fixed_gate" "$pan" "$bat" \
                "$port" "$input" "$pan_end" "$fixed_gate" "$end" ;;
        '-w kern.nxucsi_start=1') stage=1; waited=0 ;;
        '-n kern.nxucsi_start')
            if [ "$waited" -lt "$delay" ]; then echo 2; else echo "$gate_after"; fi ;;
        '-w kern.nxusbinput_query=1') stage=2; waited=0 ;;
        '-n kern.nxusbinput')
            if [ "$waited" -lt "$delay" ]; then echo 'usb_input=running gen=1 err=0 window_ms=0'
            else echo "$pair"; fi ;;
        "-w kern.nxhost_start=$target") stage=3; waited=0 ;;
        '-n kern.nxhost')
            if [ "$waited" -lt "$delay" ]; then echo "host=running gen=$target step=none"
            else echo "$result"; fi ;;
        *) echo unexpected >&3; exit 95 ;;
    esac
}
"""


@unittest.skipUnless(SH, "requires POSIX sh")
class HostTool(unittest.TestCase):
    def check(self, code, writes, *args, **changes):
        env = dict(status_keys=STATUS, snap_keys=SNAP, platform_name="Darwin", user_id="0", deny="",
                   host=IDLE, adsp="3", glink="3", pre=EVENTS, gate="3", gate_after="3", bat=BAT, pan=PAN,
                   prev=PREV, in0=INPUT, after=AFTER, get=GET, check=CHECK, pair=PAIR, result=HUB, delay="0",
                   target="3", refresh="0")
        env.update(changes)
        for name, original in (("pre_end", "pre"), ("pan_end", "pan"), ("in1", "in0"),
                               ("after_end", "after"), ("later", "after"), ("later_end", "later")):
            env.setdefault(name, env[original])
        src = SOURCE.replace("/usr/sbin/sysctl", "fake_sysctl")
        self.assertNotRegex(src, r"\bsysctl\s+-")
        proc = subprocess.run([SH, "-s", "--", *args], text=True, input=MOCK+src, capture_output=True,
                              timeout=18, env=dict(os.environ, **env))
        self.assertNotIn("unexpected", proc.stderr)
        self.assertNotIn("UNVERIFIED", proc.stdout)
        actual = [s for s in proc.stderr.splitlines() if s.startswith("-w ")]
        self.assertEqual((proc.returncode, actual), (code, writes), proc.stderr)
        return proc

    def test_passive(self):
        subprocess.run([SH, "-n"], input=SOURCE, text=True, check=True)
        self.assertEqual(SOURCE.count("sysctl -w"), 3)
        for args in ((), ("status",)):
            p = self.check(0, [], *args, user_id="501")
            self.assertEqual(p.stderr.splitlines(), [STATUS])
            self.assertIn(IDLE, p.stdout)
        for args in (("",), ("start",), ("staged-hub", "2")):
            self.check(2, [], *args)

    def test_get_voltage_and_generation_bound_handoff(self):
        for case in (dict(), dict(delay="2", after=ACK),
                     dict(get=GET.replace("402b", "802b"), check=CHECK.replace("402b", "802b")),
                     dict(host=IDLE.replace("idle gen=0", "retry gen=2"), pair=PAIR.replace("5010000", "4500000")),
                     dict(pair=PAIR.replace("5010000", "5500000").replace("ua=0", "ua=107000"))):
            with self.subTest(case=case):
                p = self.check(0, WRITES, "staged-hub", **case)
                self.assertEqual(p.stdout, HUB+"\n")
        n = 2147483647
        p = self.check(0, WRITES[:2]+[f"-w kern.nxhost_start={n}"], "staged-hub", target=str(n),
                       pre=EVENTS.replace("gen=2", f"gen={n-1}"), prev=PREV.replace("gen=2", f"gen={n-1}"),
                       after=AFTER.replace("gen=3", f"gen={n}"), get=GET.replace("gen=3", f"gen={n}"),
                       check=CHECK.replace("gen=3", f"gen={n}"), result=HUB.replace("gen=3", f"gen={n}"))
        self.assertIn(f"gen={n}", p.stdout)

    def test_registration_withdraws_battery_until_normal_refresh(self):
        registered = ACK.replace("gen=3", "gen=2").replace("reads=5", "reads=9")
        following = ACK.replace("last_gen=3", "last_gen=2").replace("reads=5", "reads=3")
        p = self.check(0, WRITES, "staged-hub", refresh="2", pre=registered, after=following)
        self.assertEqual(p.stderr.splitlines()[:4], ["-n kern.nxbat"] * 3 + [SNAP])
        self.check(1, [], "staged-hub", bat=BAT.replace("phase=6", "phase=9"))

    def test_no_unregistered_or_unsafe_requests(self):
        cases = [dict(user_id="501"), dict(platform_name="Linux"), dict(deny=SNAP), dict(host=HUB),
                 dict(adsp="1"), dict(glink="2"), dict(gate="1"), dict(pre_end=AFTER),
                 dict(bat=BAT.replace("usb=1", "usb=0")), dict(pan=PAN.replace("notices=0", "notices=1")),
                 dict(pan_end=PAN.replace("wait=0", "wait=1")), dict(in0=INPUT.replace("idle", "running")),
                 dict(prev=PREV.replace("0110", "0000")), dict(pre=EVENTS+"\nUNVERIFIED")]
        cases += [dict(pre=EVENTS.replace(a, b)) for a, b in (("enabled=1","enabled=0"),("basic=1","basic=0"),
                  ("ports=1","ports=2"),("indications=0","indications=1"), ("20000000","20000002"),
                  ("busy=0","busy=1"), ("diagnostic=0","diagnostic=1"), ("am_count=1","am_count=256"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, [], "staged-hub", **case)

    def test_get_must_be_clean_and_current(self):
        cases = [dict(deny=WRITES[0]), dict(gate_after="1"), dict(after=EVENTS), dict(after_end=EVENTS),
                 dict(in1=PAIR), dict(after=ACK.replace("reads=5", "reads=4"))]
        cases += [dict(get=GET.replace(a,b)) for a,b in (("402b0000","402b5a44"), ("402b0000","202b0000"),
                  ("402b0000","802b0001"), ("gen=3","gen=2"), ("0110","0120"), ("2800","300"),
                  ("age_ms=100","age_ms=2000"), ("2800","2800 diagnostic=1"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES[:1], "staged-hub", **case)

    def test_input_order_and_power(self):
        cases = [dict(deny=WRITES[1]), dict(later=ACK), dict(later_end=EVENTS),
                 dict(check=CHECK.replace("402b", "802b")), dict(check=CHECK.replace("300","99")),
                 dict(pair=INPUT)]
        cases += [dict(pair=PAIR.replace(a,b)) for a,b in (("5010000","4499999"), ("5010000","5500001"),
                  ("ua=0","ua=-1"), ("ua=0","ua=2147483647"), ("gen=1","gen=2"), ("gen=1","gen=0"),
                  ("age_ms=12","age_ms=300"), ("2400","2400\nUNVERIFIED"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES[:2], "staged-hub", **case)

    def test_uncertain_result_never_reissues(self):
        cases = [dict(deny=WRITES[2]), dict(deny="-n kern.nxhost"), dict(result=HUB+"\nUNVERIFIED"),
                 dict(result=HUB.replace("phy=6", "host=retained"))]
        cases += [dict(result=HUB.replace(a,b)) for a,b in (("gen=3","gen=2"), ("input=1","input=2"),
                  ("host=hub","host=retained"), ("host=hub","host=retry"), ("mbps=480","mbps=12"),
                  ("halted=1","halted=0"), ("config=1","config=0"), ("result=15","result=14"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES, "staged-hub", **case)
