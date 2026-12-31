"""Run the dock audit with a sibling sampler and fake macOS controls."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE = (ROOT / "scripts/nx729j-host-audit.sh").read_text(encoding="ascii")
SAMPLE = ("sample gen=3 input=2 status=406b0000 uv=8502000 ua=1541000 port_ms=300 input_ms=12 host_request=0\n"
          "pd_cache=ready gen=3 rdo=12340000 bc=2")
PASS = ("audit=pass gen=3 input=2 step=handoff rail=2 page=000 phy=2 err=0 "
        "reg=0a60c1a0 value=3138302a writes=0 dma=0")
BLOCKED = ("audit=blocked gen=3 input=2 step=rails rail=-3 page=701 phy=0 err=0 "
           "reg=00000000 value=00000000 writes=0 dma=0")
SOURCE_PAIR = "sample gen=3 input=2 status=403d0000 uv=5084000 ua=0 port_ms=112 input_ms=6 host_request=0"
SOURCE_PASS = PASS.replace("phy=2","phy=3")+" otg=cc2"
GATE = "-n kern.nxhost_audit_start"
READ = "-n kern.nxhost_audit"
WRITE = "-w kern.nxhost_audit_start=3"

MOCK = r"""
exec 3>&2
fake_uname() { echo "$platform"; }
fake_id() { echo "$user_id"; }
fake_stat() {
    [ "$1" = '-f' ] && [ "$2" = '%u:%Lp' ] || return 1
    case "$3" in
        .) echo "$dir_mode" ;;
        ./nx729j-host-audit.sh) echo "$audit_mode" ;;
        ./nx729j-host.sh|./nx729j-otg.sh) echo "$sample_mode" ;;
        *) echo unexpected >&3; exit 93 ;;
    esac
}
submitted=0
ticks=0
final_row=$result
fake_sleep() {
    [ "$1" = 0.10 ] || exit 92
    ticks=$((ticks+1))
}
fake_sysctl() {
    echo "$*" >&3
    [ "$*" != "$deny" ] || return 1
    case "$*" in
        '-n kern.nxhost_audit_start') echo "$gate" ;;
        '-n kern.nxhost_audit')
            if [ "$submitted" = 0 ]; then
                if [ -f measured ]; then echo "$again"; else echo "$prior"; fi
            elif [ "$ticks" -lt "$delay" ]; then
                if [ "$ticks" = 0 ]; then echo audit=busy; else echo "audit=running gen=3"; fi
            else echo "$final_row"; fi ;;
        "-w kern.nxhost_audit_start=$target") submitted=1 ;;
        *) echo unexpected >&3; exit 94 ;;
    esac
}
"""

# This is a separate process. Mock only the two output lines of sample-input,
# preserving the actual sibling lookup and clean environment handoff.
HELPER = r"""
[ "$#" = 1 ] && [ "$1" = sample-input ] && [ "$0" = ./nx729j-host.sh ] &&
    [ -z "$LEAK_ME$CDPATH" ] && [ "$LC_ALL" = C ] || { echo unexpected >&3; exit 95; }
echo sample-input >&3
: > measured
"""


@unittest.skipUnless(SH, "requires POSIX sh")
class AuditTool(unittest.TestCase):
    def check(self, code, calls, *, args=("audit-hub",), sample=SAMPLE, helper_exit=0, missing=False, **changes):
        env = dict(platform="Darwin", user_id="0", gate="0", prior="audit=idle", result=PASS, delay="0",
                   deny="", target="3", dir_mode="0:755", audit_mode="0:0644", sample_mode="0:600",
                   LEAK_ME="poison", CDPATH="/not/the/installation")
        env.update(changes)
        env.setdefault("again", env["prior"])
        src = SOURCE
        for cmd in ("sysctl", "uname", "id", "stat", "sleep"):
            path = "/usr/sbin/" if cmd == "sysctl" else "/bin/" if cmd == "sleep" else "/usr/bin/"
            src = src.replace(path+cmd, "fake_"+cmd)
        self.assertNotIn("/usr/sbin/sysctl", src)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as temp:
            folder = Path(temp) / "audit kit"
            folder.mkdir()
            script = folder / "nx729j-host-audit.sh"
            script.write_bytes((MOCK+src).encode("ascii"))
            if not missing:
                helper = HELPER + "printf '%s\\n' " + shlex.quote(sample) + f"\nexit {helper_exit}\n"
                if args==("audit-otg",):
                    helper = helper.replace("nx729j-host.sh","nx729j-otg.sh").replace("sample-input","source-sense")
                    (folder / "nx729j-otg.sh").write_bytes(helper.encode("ascii"))
                else:
                    (folder / "nx729j-host.sh").write_bytes(helper.encode("ascii"))
            proc = subprocess.run([SH, "audit kit/"+script.name, *args], text=True, capture_output=True,
                                  timeout=15, cwd=temp, env=dict(os.environ, **env))
        self.assertNotIn("unexpected", proc.stderr)
        self.assertNotIn("UNVERIFIED", proc.stdout)
        trace = proc.stderr.splitlines()
        actual = [s for s in trace if s.startswith("-w ") or s in ("sample-input","source-sense")]
        self.assertEqual((proc.returncode, actual), (code, calls), proc.stderr)
        return proc

    def test_trusted_helper_and_explicit_argument(self):
        subprocess.run([SH, "-n"], input=SOURCE, text=True, check=True)
        self.assertEqual(SOURCE.count("sysctl -w"), 1)
        self.assertNotIn("kern.nxhost_start", SOURCE)
        self.assertIn("/usr/bin/env -i", SOURCE)
        for args in ((), ("sample-input",), ("audit-hub", "3"), ("staged-hub",)):
            self.check(2, [], args=args)
        for case in (dict(platform="Linux"), dict(user_id="501"), dict(missing=True),
                     dict(dir_mode="0:775"), dict(audit_mode="501:755"), dict(sample_mode="0:666")):
            with self.subTest(case=case):
                self.check(1, [], **case)

    def test_gate_before_sampling(self):
        for case in (dict(deny=GATE), dict(deny=READ), dict(gate="1"), dict(gate="0\n"),
                     dict(prior="audit=busy"), dict(prior="audit=running gen=2"),
                     dict(prior=PASS+"\n"+PASS), dict(prior=BLOCKED.replace("dma=0", "dma=1"))):
            with self.subTest(case=case):
                self.check(1, [], **case)

    def test_fresh_measurement_and_one_audit(self):
        old = BLOCKED.replace("gen=3 input=2", "gen=2 input=1")
        for case in (dict(delay="2"), dict(prior=old), dict(result=PASS.replace("phy=2", "phy=12")),
                     dict(sample=SAMPLE.replace("406b", "402b").replace("8502000", "4500000")),
                     dict(sample=SAMPLE.replace("406b", "802b").replace("8502000", "9500000").replace("ua=1541000", "ua=0"))):
            with self.subTest(case=case):
                p = self.check(0, ["sample-input", WRITE], **case)
                self.assertEqual(p.stdout, case.get("result", PASS)+"\n")
                self.assertEqual(p.stderr.splitlines(), [GATE, READ, "sample-input", GATE, READ, WRITE] +
                                 [READ]*(1+int(case.get("delay", "0"))))
        p = self.check(1, ["sample-input", WRITE], result=BLOCKED)
        self.assertEqual(p.stdout, BLOCKED+"\n")

    def test_display_observation_is_only_a_serial_baseline(self):
        observed = PASS.replace("audit=pass","audit=observed").replace("phy=2","phy=3")+" display=cc1"
        old = observed.replace("gen=3 input=2","gen=2 input=1")
        self.check(0, ["sample-input", WRITE], prior=old)
        self.check(1, [], prior=old.replace("audit=observed","audit=pass"))
        self.check(1, ["sample-input", WRITE], result=observed)
        self.check(1, ["sample-input"], prior=observed)

    def test_source_audit(self):
        def check(code,calls,**kw):
            opts = dict(args=("audit-otg",),sample=SOURCE_PAIR,result=SOURCE_PASS)
            opts.update(kw)
            return self.check(code,calls,**opts)
        calls=["source-sense",WRITE]
        for direction in ("cc1","cc2"):
            row=SOURCE_PASS.replace("cc2",direction)
            p=check(0,calls,result=row,delay="2")
            self.assertEqual(p.stdout,row+"\n")
        p=check(1,calls,result=BLOCKED+" otg=unknown")
        self.assertEqual(p.stdout,BLOCKED+" otg=unknown\n")
        old=SOURCE_PASS.replace("gen=3 input=2","gen=2 input=1")
        self.check(0,["sample-input",WRITE],prior=old)
        check(0,calls,prior=old.replace(" otg=cc2",""))
        for invalid in (dict(missing=True),dict(sample_mode="0:666"),dict(prior=old+" otg=cc1")):
            check(1,[],**invalid)
        for sample in (SAMPLE, SOURCE_PAIR+"\n", SOURCE_PAIR+"\n"+SAMPLE.splitlines()[1],
                       SOURCE_PAIR.replace("5084000","5500001"),SOURCE_PAIR.replace("5084000","4499999"),
                       SOURCE_PAIR.replace("ua=0","ua=1"),SOURCE_PAIR.replace("403d0000","403d5804"),
                       SOURCE_PAIR.replace("403d0000","406b0000"),SOURCE_PAIR.replace("_ms=6","_ms=112")):
            check(1,["source-sense"],sample=sample)
        for row in (PASS,BLOCKED,SOURCE_PASS+" otg=cc2",SOURCE_PASS.replace("cc2","unknown"),
                    SOURCE_PASS.replace("phy=3","phy=1"),SOURCE_PASS.replace("cc2","cc3")):
            self.assertEqual(check(1,calls,result=row).stdout,"")
        self.check(1,["sample-input",WRITE],result=SOURCE_PASS)

    def test_no_request_after_bad_sample(self):
        line, cache = SAMPLE.splitlines()
        cases = [dict(helper_exit=1), dict(prior=PASS), dict(again=BLOCKED),
                 dict(prior=PASS.replace("gen=3", "gen=2")), dict(prior=PASS.replace("input=2", "input=1"))]
        cases += [dict(sample=row) for row in ("", line, cache, line+"\npd_cache=unavailable",
                  line+"\npd_cache=unmatched", line+"\n"+SAMPLE, SAMPLE+"\n"+cache, SAMPLE+"\n")]
        cases += [dict(sample=SAMPLE.replace(a,b)) for a,b in (
            ("8502000", "4499999"), ("8502000", "9500001"), ("1541000", "-1"), ("1541000", "2147483647"),
            ("406b0000", "002a0000"), ("406b0000", "406b0800"), ("406b0000", "202b0000"),
            ("gen=3", "gen=03"), ("input=2", "input=0"), ("ms=300", "ms=2000"), ("ms=12", "ms=300"),
            ("host_request=0", "host_request=1"), ("ready gen=3", "ready gen=2"),
            ("rdo=12340000", "rdo=1234000"), ("bc=2", "bc=4"), ("bc=2", "bc=2 bc=2"))]
        for case in cases:
            with self.subTest(case=case):
                p = self.check(1, ["sample-input"], **case)
                self.assertEqual(p.stdout, "")

    def test_invalid_result_or_timeout_never_retries(self):
        cases = [dict(deny=WRITE), dict(delay="30"), dict(result="audit=running gen=2"),
                 dict(result=PASS+"\nUNVERIFIED"), dict(result=PASS+"\n"), dict(result="audit=idle")]
        cases += [dict(result=PASS.replace(a,b)) for a,b in (
            ("gen=3", "gen=2"), ("input=2", "input=3"), ("step=handoff", "step=maps"),
            ("rail=2", "rail=1"), ("page=000", "page=701"), ("phy=2", "phy=0"), ("err=0", "err=1"),
            ("reg=0a60c1a0", "reg=x"), ("value=3138302a", "value=000"), ("writes=0", "writes=1"),
            ("dma=0", "dma=2"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, ["sample-input", WRITE], **case)
