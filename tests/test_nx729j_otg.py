"""Read-only source and empty-port telemetry, no controller or VBUS actions."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT/'scripts/nx729j-otg.sh').read_text(encoding='ascii')
SH = shutil.which('sh') or next((str(p) for p in [Path('C:/Program Files/Git/bin/sh.exe')] if p.is_file()), None)
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
IDLE = ("host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 "
        "value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0")
PAN = "pan=listening wait=0 notices=0 confirmed=0 err=0"
EVENT = ("events gen=10 basic=1 ports=1 enabled=1 indications=6 confirmed=6 last_gen=9 "
         "last_status=403d5804 cci=20000000 reads=3 bells=2 busy=0 diagnostic=0 features=0000 am_count=2")
BAT = "phase=6 percent=87 usb=0 details=1 status=2 uv=8350000 ua=-372000 decic=306"
CC = ("typec st=2 attached=yes cc=cc1 power=source vbus=unknown data=unknown dp=inactive "
      "ucsi=1/403d0000 model=5147 kind=02ae sink=00 sm=b9 misc=c9 peer=rd-open src=08 "
      "eusb=unforced rep=0b0e/80/80/00/00 ccmode=source term=rd-open sm_e0=a0 misc_bit7_raw=1 "
      "in11=0 cc_match=1 ucsi_gen=10 tune=08/03/05 profile=linux path=blocked gate=cc usb2=0 usb3=0")
OPEN = ("typec st=-7 attached=unknown cc=unknown power=unknown vbus=unknown data=unknown dp=inactive "
        "ucsi=1/00000000 model=5147 kind=02ae sink=00 sm=00 misc=00 peer=unknown src=00 eusb=unknown "
        "rep=0000/00/00/00/00 ccmode=unknown term=unknown mismatch=sm untrusted=c5/c6 sm_e0_xor=00 "
        "sm_low_only=1 untrusted_misc=40/40")
PORT = "ucsi=ready gen=11 version=0110 status=403d0000 age_ms=123 window_ms=4300"
PAIR = "usb_input=ready gen=2 uv=5084000 ua=0 age_ms=7 window_ms=4285"
AFTER = EVENT.replace("gen=10", "gen=11")
GETS = ["-w kern.nxucsi_start=1", "-w kern.nxusbinput_query=1"]
KEYS = ("-n kern.nxhost kern.nxadsp_start kern.nxglink_start kern.nxbat_publish kern.nxucsi_start kern.nxpan "
        "kern.nxucsi_events kern.nxbat kern.nxtypec kern.nxucsi kern.nxusbinput kern.nxbat kern.nxucsi_events "
        "kern.nxpan kern.nxucsi_start kern.nxbat_publish kern.nxhost")

MOCK = r"""
exec 3>&2
id() { echo "$uid"; }
uname() { echo Darwin; }
stage=0
sleep() { :; }
fake_sysctl() {
    echo "$*" >&3
    case "$*" in
       '-n kern.nxbat') echo "$bat" ;;
       '-n kern.nxucsi_start') echo "$gate" ;;
       '-n kern.nxusbinput') echo "$pair" ;;
       '-w kern.nxucsi_start=1') stage=1 ;;
       '-w kern.nxusbinput_query=1') stage=2 ;;
       "$keys")
           case "$stage" in
               0) e=$event; a=$event; p=$initial; i=$idle; b=$bat; s=$cc; w=$pan ;;
               1) e=$after; a=$end; p=$port; i=$idle; b=$midbat; s=$cc; w=$pan ;;
               2) e=$after; a=$final; p=$last; i=$pair; b=$finalbat; s=$cc2; w=$late ;;
               *) echo unexpected >&3; exit 93 ;;
           esac
           printf '%s\n' "$host" 3 3 3 3 "$pan" "$e" "$b" "$s" "$p" "$i" "$b" "$a" "$w" 3 3 "$host" ;;
       *) echo unexpected >&3; exit 93 ;;
    esac
}
"""

@unittest.skipUnless(CXX, "requires C++17 compiler")
class OtgCpp(unittest.TestCase):
    def test_pure_decoder(self):
        cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                 "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT/"package"]
        with tempfile.TemporaryDirectory(prefix="nx-otg-", dir=ROOT if os.name=="nt" else None) as tmp:
            env=dict(os.environ, TMP=tmp, TEMP=tmp, TMPDIR=tmp)
            binary=Path(tmp)/("otg.exe" if os.name=="nt" else "otg")
            subprocess.run([*cc,*flags,ROOT/"tests/nx729j_otg_sense.cpp","-o",binary],
                           cwd=tmp,env=env,check=True)
            subprocess.run([binary],cwd=tmp,env=env,check=True,timeout=15)

@unittest.skipUnless(SH,"requires sh")
class OtgTool(unittest.TestCase):
    def check(self, expected, calls, mode="source-sense", **changes):
        env=dict(uid="0",keys=KEYS,bat=BAT,cc=CC,host=IDLE,pan=PAN,gate="3",
                 event=EVENT,after=AFTER,port=PORT,pair=PAIR,
                 idle="usb_input=idle gen=1 err=0 window_ms=4700",
                 initial="ucsi=expired gen=10 version=0110 err=0 window_ms=4750")
        if mode=="open-sense":
            env.update(cc=OPEN, event=EVENT.replace("403d5804","00005804"),
                       after=AFTER.replace("403d5804","00005804"),
                       port=PORT.replace("403d0000","00000000"), pair=PAIR.replace("5084000","27000"))
        env.update(changes)
        for dest,src in (("end","after"),("final","after"),("midbat","bat"),("finalbat","bat"),
                         ("cc2","cc"),("late","pan"),("last","port")):
            env.setdefault(dest,env[src])
        shell=SOURCE.replace("/usr/sbin/sysctl","fake_sysctl")
        self.assertNotRegex(shell,r"\bsysctl\s+-")
        p=subprocess.run([SH,"-s","--",mode],input=MOCK+shell,text=True,capture_output=True,
                         env=dict(os.environ,**env),timeout=18)
        self.assertNotIn("unexpected",p.stderr)
        self.assertEqual((p.returncode,[s for s in p.stderr.splitlines() if s.startswith("-w ")]),
                         (expected,GETS[:calls]),p.stderr)
        if expected:self.assertEqual(p.stdout,"")
        return p.stdout

    def test_source(self):
        self.assertEqual(SOURCE.count("sysctl -w"),2)
        self.assertEqual(self.check(0,2),"sample gen=11 input=2 status=403d0000 uv=5084000 ua=0 "
                         "port_ms=123 input_ms=7 host_request=0\n")
        other=CC.replace("cc=cc1","cc=cc2").replace("misc=c9","misc=cb").replace("in11=0","in11=1")
        self.check(0,2,cc=other)

    def test_27867a2_detach_and_reverse_attach(self):
        # Phone observations. Only the initial expired windows and the
        # intermediate poll times are synthetic. The new GET can reset
        # reads/bells while the prior acknowledged indication stays intact.
        blank = EVENT.replace("gen=10","gen=12").replace("gen=9","gen=11").replace(
            "indications=6 confirmed=6","indications=8 confirmed=8").replace("403d5804","00005804")
        out = self.check(0,2,"open-sense", event=blank,after=blank.replace("gen=12","gen=13"),
            bat="phase=6 percent=86 usb=0 details=1 status=2 uv=8335000 ua=-293000 decic=306",
            initial="ucsi=expired gen=12 version=0110 err=0 window_ms=4750",
            idle="usb_input=idle gen=2 err=0 window_ms=4700",
            port="ucsi=ready gen=13 version=0110 status=00000000 age_ms=108 window_ms=4588",
            pair="usb_input=ready gen=3 uv=27000 ua=0 age_ms=5 window_ms=4538")
        self.assertIn("gen=13 input=3 status=00000000 uv=27000 ua=0",out)
        event = EVENT.replace("gen=10","gen=14").replace("gen=9","gen=14").replace(
            "indications=6 confirmed=6","indications=9 confirmed=9")
        reverse = CC.replace("cc=cc1","cc=cc2").replace("misc=c9","misc=cb").replace(
            "in11=0","in11=1").replace("gen=10","gen=14").replace("gate=cc","gate=pending")
        sample = dict(
            cc=reverse, event=event.replace("reads=3 bells=2","reads=5 bells=4"),
            after=event.replace("events gen=14","events gen=15"),
            bat="phase=6 percent=85 usb=0 details=1 status=2 uv=8297000 ua=-250000 decic=302",
            initial="ucsi=expired gen=14 version=0110 err=0 window_ms=4750",
            idle="usb_input=idle gen=3 err=0 window_ms=4700",
            port="ucsi=ready gen=15 version=0110 status=403d0000 age_ms=112 window_ms=3985",
            pair="usb_input=ready gen=4 uv=5084000 ua=0 age_ms=6 window_ms=3939")
        self.assertIn("gen=15 input=4 status=403d0000 uv=5084000 ua=0",self.check(0,2,**sample))
        # A second invocation must not accept the stale gen 14 CC.
        sample.update(event=sample["after"],initial=sample["initial"].replace("gen=14","gen=15"))
        self.check(1,0,**sample)

    def test_open(self):
        self.assertIn("status=00000000 uv=27000 ua=0",self.check(0,2,"open-sense"))
        for sm,misc in (("c2/c3","00/00"),("c3/c2","40/40"),("c6/c5","00/00")):
            self.check(0,2,"open-sense",cc=OPEN.replace("c5/c6",sm).replace("40/40",misc))
        self.check(0,2,"open-sense",cc=OPEN.replace("40/40","82/82")+" cc_open_hint=1")
        self.check(1,0,"open-sense",cc=OPEN.replace("40/40","00/40"))
        self.check(1,0,"open-sense",cc=CC)

    def test_no_requests_on_unsafe_or_unidentified_attachment(self):
        self.check(2,0,"enable")
        for issue in [dict(uid="501"),dict(bat=BAT.replace("usb=0","usb=1")),
                      dict(bat=BAT.replace("status=2","status=1")),dict(host=IDLE.replace("writes=0","writes=1")),
                      dict(cc=CC.replace("misc=c9","misc=cd")),dict(cc=CC+" vconn_oc=1"),
                      dict(cc=CC.replace("cc_match=1","cc_match=0")),dict(cc=CC.replace("gen=10","gen=9")),
                      dict(cc=CC.replace("src=08","src=04")),dict(cc=OPEN),dict(cc=CC+" cc=cc1"),
                      dict(event=EVENT.replace("confirmed=6","confirmed=5")),dict(event=EVENT+"\n"),
                      dict(event=EVENT.replace("403d5804","403d8000")),dict(pan=PAN.replace("wait=0","wait=1"))]:
            with self.subTest(issue=issue):self.check(1,0,**issue)

    def test_abort_before_input(self):
        for issue in [dict(after=EVENT),dict(end=EVENT),dict(gate="4"),
                      dict(after=AFTER.replace("indications=6 confirmed=6","indications=7 confirmed=7")),
                      dict(port=PORT.replace("403d0000","403d5804")),dict(port=PORT.replace("403d0000","402b0000")),
                      dict(midbat=BAT.replace("usb=0","usb=1")),dict(midbat=BAT.replace("306","307"))]:
            with self.subTest(issue=issue):self.check(1,1,**issue)

    def test_drop_late_reply(self):
        for issue in [dict(pair=PAIR.replace("gen=2","gen=1")),dict(pair=PAIR.replace("age_ms=7","age_ms=123")),
                      dict(pair=PAIR.replace("5084000","-1")),dict(pair=PAIR+"\n"),dict(late=PAN.replace("err=0","err=1")),
                      dict(last=PORT.replace("gen=11","gen=12")),dict(final=EVENT),dict(cc2=OPEN),
                      dict(finalbat=BAT.replace("status=2","status=1"))]:
            with self.subTest(issue=issue):self.check(1,2,**issue)

if __name__=="__main__":
    unittest.main()
