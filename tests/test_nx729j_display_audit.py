"""Exercise the display-only audit with a simulated macOS USB-C port."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
NAME = "nx729j-display-audit.sh"
SOURCE = (ROOT / "scripts" / NAME).read_text(encoding="ascii")
SAMPLE = ("sample gen=8 input=4 status=406b0000 uv=4797000 ua=1000000 port_ms=300 input_ms=12 host_request=0\n"
          "pd_cache=ready gen=8 rdo=12340000 bc=2")
OBSERVED = ("audit=observed gen=8 input=4 step=handoff rail=2 page=000 phy=3 err=0 "
            "reg=0013905c value=00000000 writes=0 dma=0 display=cc1")
BLOCKED = ("audit=blocked gen=8 input=4 step=rails rail=-3 page=701 phy=0 err=0 "
           "reg=00000000 value=00000000 writes=0 dma=0 display=unknown")
PREVIOUS = BLOCKED.replace("gen=8 input=4", "gen=7 input=3")
GATE = "-n kern.nxscreen_audit_start"
READ = "-n kern.nxhost_audit"
WRITE = "-w kern.nxscreen_audit_start=8"
TRACE = [GATE, READ, "sample-input", GATE, READ, WRITE, READ]
MOCK = r"""
exec 3>&2
fake_uname() { echo "$platform"; }
fake_id() { echo "$user_id"; }
fake_stat() {
    [ "$1" = '-f' ] && [ "$2" = '%u:%Lp' ] || return 1
    case "$3" in
        .) echo "$dir_mode" ;;
        ./nx729j-display-audit.sh) echo "$audit_mode" ;;
        ./nx729j-host.sh) echo "$sample_mode" ;;
        *) echo unexpected >&3; exit 93 ;;
    esac
}
submitted=0
ticks=0
fake_sleep() { [ "$1" = 0.10 ] || exit 92; ticks=$((ticks+1)); }
fake_sysctl() {
    echo "$*" >&3
    [ "$*" != "$deny" ] || return 1
    case "$*" in
        '-n kern.nxscreen_audit_start') echo "$gate" ;;
        '-n kern.nxhost_audit')
            if [ "$submitted" = 0 ]; then
                if [ -f measured ]; then echo "$again"; else echo "$prior"; fi
            elif [ "$ticks" -lt "$delay" ]; then
                if [ "$ticks" = 0 ]; then echo audit=busy; else echo "audit=running gen=8"; fi
            else echo "$final_row"; fi ;;
        '-w kern.nxscreen_audit_start=8') submitted=1 ;;
        *) echo unexpected >&3; exit 94 ;;
    esac
}
"""
HELPER = r"""
[ "$#" = 1 ] && [ "$1" = sample-input ] && [ "$0" = ./nx729j-host.sh ] &&
    [ -z "$LEAK_ME$CDPATH" ] && [ "$LC_ALL" = C ] || { echo unexpected >&3; exit 95; }
echo sample-input >&3
: > measured
"""
# Feed the unmodified sample-input logic a previously expired GET with
# nine acknowledged PANs. No nxalt row is available or required here.
TELEMETRY = r"""
uname() { echo Darwin; }
id() { echo 0; }
stage=0
bat="phase=6 percent=85 usb=1 details=1 status=1 uv=8297000 ua=250000 decic=302"
pan="pan=listening wait=0 notices=9 confirmed=9 err=0"
host="host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0"
fresh="usb_input=ready gen=4 uv=4797000 ua=1000000 age_ms=12 window_ms=3000"
fake_telemetry() {
    case "$*" in
        '-n kern.nxbat') echo "$bat" ;;
        '-w kern.nxucsi_start=1') echo "$*" >&3; stage=1 ;;
        '-n kern.nxucsi_start') echo 3 ;;
        '-w kern.nxusbinput_query=1') echo "$*" >&3; stage=2 ;;
        '-n kern.nxusbinput') echo "$fresh" ;;
        '-n kern.nxpd_contract') echo 'pd_cache=ready gen=8 version=0110 status=406b0000 age_ms=310 rdo=12340000 bc=2' ;;
        *nxalt*) echo unexpected >&3; exit 95 ;;
        '-n kern.nxhost kern.nxadsp_start '*)
            gen=7; port="ucsi=expired gen=7 version=0110 err=0 window_ms=3000"
            input="usb_input=expired gen=3 err=0 window_ms=3000"
            if [ "$stage" != 0 ]; then
                gen=8; port="ucsi=ready gen=8 version=0110 status=406b0000 age_ms=300 window_ms=3000"
            fi
            if [ "$stage" = 2 ]; then input=$fresh; fi
            ev="events gen=$gen basic=1 ports=1 enabled=1 indications=2 confirmed=2 last_gen=7 last_status=406b5a44 cci=20000000 reads=3 bells=2 busy=0 diagnostic=0 features=0000 am_count=2"
            printf '%s\n' "$host" 3 3 "$ev" 3 "$pan" "$bat" "$port" "$input" "$pan" 3 "$ev" ;;
        *) echo unexpected >&3; exit 96 ;;
    esac
}
"""


@unittest.skipUnless(SH, "requires POSIX sh")
class DisplayAudit(unittest.TestCase):
    def check(self, code, calls, *, args=("audit-display",), sample=SAMPLE, helper_exit=0, missing=False,
              telemetry=None, output="", **changes):
        env = dict(platform="Darwin", user_id="0", gate="0", prior="audit=idle", final_row=OBSERVED, delay="0",
                   deny="", dir_mode="0:755", audit_mode="0:0644", sample_mode="0:600",
                   LEAK_ME="poison", CDPATH="/not/the/installation")
        env.update(changes)
        env.setdefault("again", env["prior"])
        source = SOURCE
        for cmd in ("sysctl", "uname", "id", "stat", "sleep"):
            prefix = "/usr/sbin/" if cmd == "sysctl" else "/bin/" if cmd == "sleep" else "/usr/bin/"
            source = source.replace(prefix+cmd, "fake_"+cmd)
        self.assertNotIn("/usr/sbin/sysctl", source)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp) / "audit kit"
            folder.mkdir()
            (folder / NAME).write_bytes((MOCK+source).encode("ascii"))
            if not missing:
                if telemetry is None:
                    helper = HELPER + "printf '%s\\n' " + shlex.quote(sample) + f"\nexit {helper_exit}\n"
                else:
                    sibling = (ROOT / "scripts/nx729j-host.sh").read_text(encoding="ascii")
                    helper = HELPER + telemetry + sibling.replace("/usr/sbin/sysctl", "fake_telemetry")
                (folder / "nx729j-host.sh").write_bytes(helper.encode("ascii"))
            proc = subprocess.run([SH, "audit kit/"+NAME, *args], text=True, capture_output=True,
                                  timeout=25, cwd=tmp, env=dict(os.environ, **env))
        self.assertNotIn("unexpected", proc.stderr)
        actual = [s for s in proc.stderr.splitlines() if s.startswith(("-n ", "-w ")) or s == "sample-input"]
        self.assertEqual((proc.returncode, actual, proc.stdout), (code, calls, output), proc.stderr)

    def test_real_sampler_once_no_dp_dependency(self):
        trace = TRACE[:3] + ["-w kern.nxucsi_start=1", "-w kern.nxusbinput_query=1"] + TRACE[3:]
        self.check(0, trace, telemetry=TELEMETRY, output=OBSERVED+"\n")
        for a, b in (("usb=1", "usb=0"), ("confirmed=9", "confirmed=8"), ("busy=0", "busy=1")):
            self.check(1, TRACE[:3], telemetry=TELEMETRY.replace(a, b))
        self.check(1, trace[:5], telemetry=TELEMETRY.replace("ready gen=4", "ready gen=3"))

    def test_only_explicit_trusted_invocation(self):
        subprocess.run([SH, "-n"], input=SOURCE, text=True, check=True)
        self.assertEqual(SOURCE.count("sysctl -w"), 1)
        for key in ("nxhost_start", "nxhid", "nxhost_audit_start", "nxalt", "nxprobe", "staged-hub"):
            self.assertNotIn(key, SOURCE)
        for args in ((), ("audit-hub",), ("audit-display", "8")):
            self.check(2, [], args=args)
        for case in (dict(platform="Linux"), dict(user_id="501"), dict(missing=True),
                     dict(dir_mode="0:775"), dict(audit_mode="501:755"), dict(sample_mode="0:666")):
            self.check(1, [], **case)
        self.check(1, [GATE], gate="1")
        self.check(1, [GATE], deny=GATE)
        for prior in ("audit=busy", "audit=running gen=7", OBSERVED.replace("observed", "pass")):
            self.check(1, TRACE[:2], prior=prior)

    def test_observed_or_blocked_only(self):
        for direction, voltage in (("cc1", "4500000"), ("cc2", "9500000")):
            row = OBSERVED.replace("cc1", direction)
            self.check(0, TRACE+[READ, READ], delay="2", prior=PREVIOUS, final_row=row, output=row+"\n",
                       sample=SAMPLE.replace("4797000", voltage).replace("ua=1000000", "ua=0"))
        checked=OBSERVED.replace("observed","checked")
        self.check(0, TRACE, prior=checked.replace("gen=8 input=4","gen=7 input=3"), output=OBSERVED+"\n")
        self.check(1, TRACE, final_row=checked)
        self.check(1, TRACE, final_row=BLOCKED, output=BLOCKED+"\n")
        self.check(1, TRACE[:-1], deny=WRITE)
        self.check(1, TRACE+[READ]*24, delay="30")

    def test_stale_or_unhealthy_pair(self):
        for prior in (PREVIOUS.replace("gen=7", "gen=8"), PREVIOUS.replace("input=3", "input=4")):
            self.check(1, TRACE[:3], prior=prior)
        self.check(1, TRACE[:5], again=PREVIOUS)
        self.check(1, TRACE[:3], helper_exit=1)
        self.check(1, TRACE[:3], sample=SAMPLE.splitlines()[0])
        self.check(1, TRACE[:3], sample=SAMPLE+"\n")
        for a, b in (("406b0000", "402b0000"), ("406b0000", "406b5a44"), ("406b0000", "403d0000"),
                     ("4797000", "4499999"), ("4797000", "9500001"), ("ua=1000000", "ua=-1"),
                     ("gen=8", "gen=08"), ("input=4", "input=0"), ("ms=300", "ms=2000"),
                     ("ms=12", "ms=300"), ("host_request=0", "host_request=1"), ("ready gen=8", "ready gen=7"),
                     ("rdo=12340000", "rdo=1234"), ("rdo=12340000", "rdo=00000000"), ("bc=2", "bc=4")):
            with self.subTest(a=a, b=b):
                self.check(1, TRACE[:3], sample=SAMPLE.replace(a, b))

    def test_unknown_or_inconsistent_result_never_retries(self):
        for a, b in (("observed", "pass"), ("display=cc1", "otg=cc1"), (" display=cc1", ""),
                     ("cc1", "unknown"), ("cc1", "cc2\n"), ("gen=8", "gen=7"), ("input=4", "input=3"),
                     ("handoff", "maps"), ("rail=2", "rail=1"), ("page=000", "page=701"), ("phy=3", "phy=2"),
                     ("err=0", "err=1"), ("writes=0", "writes=1"), ("dma=0", "dma=1")):
            with self.subTest(a=a, b=b):
                self.check(1, TRACE, final_row=OBSERVED.replace(a, b))
