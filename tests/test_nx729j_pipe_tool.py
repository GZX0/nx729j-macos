"""Synthetic plain-dock records only. No hardware or actual sysctl."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or shutil.which("sh", path="C:/Program Files/Git/bin")
NAME = "nx729j-pipe.sh"
STUB = """
test_uname() { echo Darwin; }
test_id() { echo 0; }
test_stat() { echo "$trust"; }
test_sleep() { echo unexpected >> actions; exit 82; }
test_sh() {
    if [ -f measured ]; then want="sample-follow 9 5"; else want=sample-first; fi
    [ "$*" = "./nx729j-host.sh $want" ] || { echo unexpected >> actions; exit 82; }
    echo measure >> actions
    if [ -f measured ]; then cat second; else : > measured; cat first; fi
}
test_sysctl() {
    case "$*" in
        "-n kern.nxss_check"|"-n kern.nxss_start"|"-n kern.nxss_hid") echo 0 ;;
        "-n kern.nxss_cold_check"|"-n kern.nxss_cold"|"-n kern.nxss_cold_hid") echo 0 ;;
        "-n kern.nxss_read"|"-n kern.nxss_cold_read") echo 0 ;;
        "-w kern.nxss_read=10") echo marker >> actions ;;
        "-w kern.nxss_cold_read=10") echo cold-marker >> actions ;;
        "-n kern.nxhost_audit") cat audit ;;
        "-n kern.nxhost") cat result ;;
        "-w kern.nxss_check=9") echo check >> actions ;;
        "-w kern.nxss_cold_check=9") echo cold-check >> actions ;;
        "-w kern.nxss_cold=10") echo cold-start >> actions ;;
        "-w kern.nxss_cold_hid=10") echo cold-paired >> actions; : > launched ;;
        "-w kern.nxss_start=10") echo start >> actions ;;
        "-w kern.nxhid_keep=10") echo arm >> actions ;;
        "-w kern.nxhid_keep=0") echo end >> actions ;;
        "-n kern.nxhid_watch")
            if [ -f launched ]; then cat result
            else echo "watch=armed root=10 input=6 mode=1 port=10 pair=6 rounds=0 stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0"
            fi ;;
        "-w kern.nxss_hid=10") echo paired >> actions; : > launched ;;
        *) echo unexpected >> actions; exit 83 ;;
    esac
}
"""
FIRST = ("sample gen=9 input=5 status=402b0000 uv=4802000 ua=1044000 port_ms=90 input_ms=35 host_request=0\n"
         "pd_cache=ready gen=9 rdo=1304b12c bc=2")
SECOND = FIRST.replace("gen=9", "gen=10").replace("input=5", "input=6")
AUDIT = ("audit=pipe gen=9 input=5 step=pipe rail=2 page=000 phy=3 err=0 reg=0a60c2c0 value=00000000 "
         "writes=0 dma=0")
RESULT = ("host=hub gen=10 step=hub input=6 rail=2 page=000 dma=2 pinned=1 phy=10 err=0 reg=0a600044 "
          "value=00000001 writes=31 repeater=0 xhc=12 result=15 completions=9 halted=1 mbps=5000 config=3")


@unittest.skipUnless(SH, "requires sh")
class Pipe(unittest.TestCase):
    def simulate(self, action="probe", first=FIRST, second=SECOND, audit=AUDIT, result=RESULT,
                 trust="0:755", calls=4, success=False):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as td:
            src = (ROOT / "scripts" / NAME).read_text(encoding="ascii")
            watch = (ROOT / "scripts/nx729j-hid-watch.inc").read_text(encoding="ascii")
            for binary in ("/usr/bin/uname", "/usr/bin/id", "/usr/bin/stat", "/usr/sbin/sysctl", "/bin/sleep", "/bin/sh"):
                src = src.replace(binary, "test_"+Path(binary).name)
                watch = watch.replace(binary, "test_"+Path(binary).name)
            for n, s in [("nx729j-hid-watch.inc",watch), (NAME, STUB+src), ("nx729j-host.sh", "exit 76"), ("first", first), ("second", second),
                         ("audit", audit), ("result", result)]:
                (Path(td) / n).write_bytes((s+"\n").encode())
            (Path(td) / "actions").touch()
            p = subprocess.run([SH, NAME, action], text=True, capture_output=True, timeout=25,
                               cwd=td, env=dict(os.environ, trust=trust))
            prefix="cold-" if action.startswith("cold-") else ""
            expected=["measure", prefix+"check", "measure", prefix+("paired" if action.endswith("hid") else "start")]
            if action.endswith("read-marker"):
                expected[3:]=[prefix+"marker"]
            if action.endswith("keep-hid"):
                expected[3:]=["arm",prefix+"paired","end"]
            self.assertEqual((Path(td)/"actions").read_text().splitlines(), expected[:calls], p.stderr)
            self.assertNotIn("private", p.stdout+p.stderr)
            self.assertEqual(p.returncode==0, success, p.stderr)
            if success:
                self.assertEqual(p.stdout.splitlines(), [audit] if calls==2 else [audit, result])

    def test_audit_and_probe(self):
        self.simulate(action="audit", calls=2, success=True)
        for speed in ("5000", "10000"):
            self.simulate(success=True, result=RESULT.replace("5000", speed))

    def test_explicit_cold_only(self):
        audit=AUDIT.replace("pipe","cold")
        suffix=" cold=1 qmp=0 isolated=1"
        self.simulate("cold-audit",audit=audit,calls=2,success=True)
        self.simulate("cold-probe",audit=audit,result=RESULT+suffix,success=True)
        self.simulate("cold-probe",audit=AUDIT,calls=2)
        self.simulate("probe",audit=audit,calls=2)
        self.simulate("probe",result=RESULT+suffix)
        for status in ("", suffix[:-1]+"0", suffix.replace("qmp=0","qmp=2"), suffix+" private"):
            self.simulate("cold-probe",audit=audit,result=RESULT+status)
        hid=(RESULT.replace("step=hub","step=paired").replace("xhc=12","xhc=25")
             .replace("completions=9","completions=23").replace("mbps=5000","mbps=480")
             + " hid=1 inputs=1 input_err=0 unresolved=0 kbd_reports=0 mouse_reports=1 ss_mbps=5000")
        self.simulate("cold-hid",audit=audit,result=hid+suffix,success=True)
        self.simulate("cold-hid",audit=audit,result=hid)
        row=("watch=live root=10 input=6 mode=1 port=12 pair=8 rounds=2 stop=0 reason=0 "
             "inputs=2 kbd_reports=123 mouse_reports=458")
        self.simulate("cold-keep-hid",audit=audit,result=row,calls=5,success=True)

    def test_marker(self):
        proof=RESULT.replace("step=hub","step=marker").replace("xhc=12 result=15 completions=9",
             "xhc=26 result=23 completions=142")+(" media=10 port=3 downstream=5000 cc=1 bot=6 "
             "tags=17 replies=17 file=6 reads=14 matched=65536 verified=1 unresolved=0")
        self.simulate("read-marker",result=proof,success=True)
        high=proof.replace("mbps=5000","mbps=10000")
        self.simulate("read-marker",result=high,success=True)
        self.simulate("read-marker",result=high.replace("downstream=5000","downstream=10000"),success=True)
        self.simulate("cold-read-marker",audit=AUDIT.replace("pipe","cold"),
                      result=proof+" cold=1 qmp=0 isolated=1",success=True)
        self.simulate("cold-read-marker",audit=AUDIT.replace("pipe","cold"),result=proof)
        self.simulate("probe",result=proof)
        self.simulate("read-marker",result=RESULT)
        for before,after in (("halted=1","halted=0"),("verified=1","verified=0"),("cc=1","cc=13"),
                             ("matched=65536","matched=65535"),("unresolved=0","unresolved=1"),
                             ("replies=17","replies=16"),("reads=14","reads=11"),("gen=10","gen=9"),
                             ("downstream=5000","downstream=10000"),("port=3","port=9"),
                             ("media=10","media=9"),("file=6","file=4")):
            self.simulate("read-marker",result=proof.replace(before,after))
        self.simulate("read-marker",result=proof+" extra=0")
        self.simulate("read-marker",result=proof+"\n"+proof)

    def test_continuous_companion(self):
        row=("watch=live root=10 input=6 mode=1 port=12 pair=8 rounds=2 stop=0 reason=0 "
             "inputs=2 kbd_reports=123 mouse_reports=458")
        self.simulate(action="keep-hid", result=row, calls=5, success=True)
        self.simulate(action="keep-hid", result=row.replace("mode=1", "mode=2"), calls=6)
        self.simulate(action="keep-hid", result=row.replace("pair=8", "pair=7"), calls=6)
        self.simulate(action="keep-hid", result=row.replace("stop=0", "stop=1"), calls=6)

    def test_companion_hid(self):
        dual = (RESULT.replace("step=hub", "step=paired").replace("xhc=12", "xhc=25")
                .replace("completions=9", "completions=22").replace("mbps=5000", "mbps=480")
                + " hid=1 inputs=2 input_err=0 unresolved=0 kbd_reports=0 mouse_reports=2 ss_mbps=10000")
        self.simulate(action="hid", result=dual, success=True)
        self.simulate(action="hid", result=dual.replace("22 ", "23 ").replace("10000", "5000"), success=True)
        self.simulate(action="hid", result=RESULT)
        self.simulate(action="probe", result=dual)
        self.simulate(action="hid", second=SECOND.replace("402b", "406b"), calls=3)
        for old,new in (("step=paired","step=hub"), ("inputs=2","inputs=0"), ("ss_mbps=10000","ss_mbps=480"),
                        ("unresolved=0","unresolved=1"), ("mbps=480","mbps=5000"), ("xhc=25","xhc=12"),
                        ("completions=22","completions=7"), ("input_err=0","input_err=2"), ("halted=1","halted=0")):
            self.simulate(action="hid", result=dual.replace(old,new))

    def test_untrusted_and_bad_source(self):
        self.simulate(trust="0:775", calls=0)
        self.simulate(action="force", calls=0)
        for wrong in (FIRST.replace("402b", "406b"), FIRST.replace("4802000", "4749999"),
                      FIRST.replace("4802000", "5250001"), FIRST.replace("ua=1", "ua=-1"),
                      FIRST+"\nprivate", FIRST.replace("gen=9 rdo", "gen=8 rdo")):
            self.simulate(first=wrong, calls=1)

    def test_binding(self):
        for wrong in ("pass", "blocked", "checked", "dpair"):
            self.simulate(audit=AUDIT.replace("audit=pipe", "audit="+wrong), calls=2)
        for wrong in (SECOND.replace("gen=10", "gen=11"), SECOND.replace("input=6", "input=5"),
                      SECOND.replace("1304b12c", "1304b12d"), SECOND.replace("bc=2", "bc=0")):
            self.simulate(second=wrong, calls=3)

    def test_report(self):
        for wrong in (RESULT.replace("mbps=5000", "mbps=480"), RESULT.replace("halted=1", "halted=0"),
                      RESULT.replace("completions=9", "completions=7"), RESULT+" private"):
            self.simulate(result=wrong)
