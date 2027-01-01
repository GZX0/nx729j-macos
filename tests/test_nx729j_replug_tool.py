"""Two new measurements and host evidence. No real sysctl or USB access."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or shutil.which("sh", path="C:/Program Files/Git/bin")
NAME = "nx729j-replug.sh"
FIELDS = " base=3 original=1 mode=1 changed=0 "
BEFORE = "replug=parked"+FIELDS+"gen=0 input=0 count=0 stage=0 offset=0000 attempts=0 polls=0 eligible=1"
CHECK = "replug=checked"+FIELDS+"gen=8 input=6 count=0 stage=5 offset=0044 attempts=0 polls=0 eligible=1"
LIVE = "replug=running"+FIELDS+"gen=9 input=7 count=1 stage=9 offset=0838 attempts=1 polls=1 eligible=0"
FIRST = ("sample gen=8 input=6 status=402b0000 uv=4870000 ua=1000 port_ms=160 input_ms=16 host_request=0\n"
         "pd_cache=ready gen=8 rdo=1304b12c bc=2")
SECOND = FIRST.replace("gen=8","gen=9").replace("input=6","input=7")
LEASE = ("watch=port root=9 input=7 mode=1 port=11 pair=9 rounds=2 stop=0 reason=0 "
         "inputs=2 kbd_reports=3 mouse_reports=4")
NATIVE = ("native=running gen=9 phase=9 err=0 port=1 claims=3 devices=3 active=3 pipes=5 pending=2 "
          "requests=20 completed=18 aborted=0 denied=0 route_err=0 route=00000000 speed=0 unsupported=2 "
          "setup=8006 ports=4 addressed=2 isolated=0 selected=2 input=2 lost=0 controls=12 bitmap=1 "
          "blocked=2 stale=0 keys=3 mouse=4")
STUB = r"""
mock_ioreg() {
    [ "$*" = "-p IOService -r -n nx729j-physical-usb2 -w0" ] || exit 73
    echo '<class NxNativeController, id 1>'
    echo '<class NxNativePort, id 2>'
    echo 'private <class IOUSBHostDevice, id 3>'
    echo '<class IOUSBHostInterface, id 4>'
    echo 'private <class IOUSBHostDevice, id 5>'
    echo '<class IOUSBHostInterface, id 6>'
    if [ "$family" = yes ]; then echo '<class IOUSBHostHIDDevice, id 7>'; fi
}
mock_uname() { echo Darwin; }
mock_id() { echo "$who"; }
mock_stat() { echo "$trust"; }
mock_sleep() { :; }
mock_env() {
    [ "$1" = -i ] && [ "$3" = LC_ALL=C ] && [ "$4" = /bin/sh ] &&
        [ "$5" = ./nx729j-host.sh ] || exit 72
    shift 5
    case "$*" in
        "sample-$method-first") echo measure >> calls; printf '%s\n' "$sample1" ;;
        "sample-$method-follow 8 6") echo measure >> calls; printf '%s\n' "$sample2" ;;
        *) echo bad >> calls; exit 73 ;;
    esac
}
mock_sysctl() {
    case "$*" in
        "-n kern.nxreplug_check"|"-n kern.nxreplug_start"|"-n kern.nxhid_keep") echo 0 ;;
        "-w kern.nxreplug_check=8") echo check >> calls; : > checked ;;
        "-w kern.nxreplug_start=9") echo start >> calls; : > running; [ "$deny" = no ] ;;
        "-n kern.nxhid_watch") echo "$lease" ;;
        "-n kern.nxnative") echo "$evidence" ;;
        "-w kern.nxhid_keep=0") echo stop >> calls ;;
        "-n kern.nxreplug")
            if [ -f running ]; then
                if [ ! -f started ]; then : > started; echo "$starting"; else echo "$live"; fi
            elif [ -f checked ]; then echo "$proof"
            else echo "$offered"; fi ;;
        "-n kern.nxreplug kern.nxhost kern.nxhid_watch") echo status ;;
        *) echo bad >> calls; exit 71 ;;
    esac
}
"""


@unittest.skipUnless(SH, "requires sh")
class Replug(unittest.TestCase):
    def model(self,cmd="start",calls="measure check measure start",ok=False,mode=1,system=False,**overrides):
        kit=ROOT/"scripts"
        script=(kit/NAME).read_text(encoding="ascii")
        watch=(kit/"nx729j-hid-watch.inc").read_text(encoding="ascii")
        for path in ("/usr/bin/uname","/usr/bin/id","/usr/bin/stat","/usr/bin/env","/usr/sbin/sysctl","/usr/sbin/ioreg","/bin/sleep"):
            script=script.replace(path,"mock_"+Path(path).name)
            watch=watch.replace(path,"mock_"+Path(path).name)
        opts=dict(family="yes",evidence=NATIVE,trust="0:755",who="0",deny="no",sample1=FIRST,sample2=SECOND,proof=CHECK,lease=LEASE,
                  live=LIVE,offered=BEFORE,method="source" if mode==2 else "replug",
                  starting=LIVE.replace("running","starting").replace("count=1","count=0"))
        for k,v in opts.items():
            if system and k in ("proof","live","offered","starting"):
                v+=" native=1"
            v=v.replace("mode=1","mode="+str(mode))
            if mode==2: v=v.replace("402b","403d").replace("1304b12c","00000000").replace("bc=2","bc=0")
            if mode in (3,4): v=v.replace("402b","406b")
            opts[k]=v
        with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as d:
            for n,value in ((NAME,STUB+script),("nx729j-hid-watch.inc",watch),("nx729j-host.sh","exit 73"),("calls","")):
                (Path(d)/n).write_bytes(value.encode("ascii"))
            p=subprocess.run([SH,NAME,*cmd.split()],cwd=d,env=dict(os.environ,**{**opts,**overrides}),
                             text=True,capture_output=True,timeout=24)
            self.assertEqual((Path(d)/"calls").read_text().splitlines(),calls.split(),p.stderr)
            self.assertEqual(p.returncode==0,ok,p.stdout+p.stderr)
            self.assertNotIn("private",p.stdout+p.stderr)
            return p.stdout

    def test_positive(self):
        self.model("status","",True,who="501")
        self.assertIn("replug=checked",self.model("check","measure check",True))
        for m in range(1,5):
            self.assertIn("inputs=2",self.model(mode=m,ok=True))

    def test_native_replug(self):
        for mode in (1,3,4):
            out=self.model(system=True,mode=mode,ok=True)
            self.assertIn("hid_services=1",out)
            self.assertIn("native=running gen=9",out)
        fail="measure check measure start stop"
        self.model(system=True,mode=2,calls="")
        self.model(system=True,proof=CHECK+" native=0",calls="measure check")
        self.model(system=True,live=LIVE)
        self.model(system=True,offered=BEFORE+" native=2",calls="")
        self.model(system=True,offered=BEFORE.replace("eligible=1","eligible=0")+" native=1",calls="")
        self.model(system=True,evidence=NATIVE.replace("gen=9","gen=3"),calls=fail)
        self.model(system=True,evidence=NATIVE.replace("completed=18","completed=17"),calls=fail)
        self.model(system=True,family="no",calls=fail)
        self.model(ok=True,offered=BEFORE+" native=0",proof=CHECK+" native=0",live=LIVE+" native=0")

    def test_before_reset(self):
        self.model("start 9","")
        self.model(who="501",calls="")
        self.model(trust="0:777",calls="")
        for bad in (BEFORE.replace("parked","retained"),BEFORE.replace("mode=1","mode=5"),
                    BEFORE.replace("eligible=1","eligible=0"),BEFORE+"\nprivate"):
            self.model(offered=bad,calls="")
        self.model(sample1=FIRST.replace("4870000","4652000"),calls="measure")
        self.model(sample1=FIRST.replace("402b","406b"),calls="measure")
        self.model(proof=CHECK.replace("base=3","base=4"),calls="measure check")
        self.model(proof=CHECK.replace("attempts=0","attempts=1"),calls="measure check")
        self.model(sample2=SECOND.replace("input=7","input=8"),calls="measure check measure")

    def test_single_start(self):
        self.model(deny="yes")
        self.model(live=LIVE.replace("stage=9","stage=7"))
        self.model(live=LIVE.replace("attempts=1","attempts=2"))
        self.model(live=LIVE.replace("count=1","count=0"))
        self.model(lease=LEASE.replace("mode=1","mode=5"))
        self.model(lease=LEASE.replace("root=9","root=8"))
        self.model(lease=LEASE.replace("pair=9","pair=8"))
        self.model(lease=LEASE.replace("watch=port","watch=lost"))
        self.model(lease=LEASE+"\nprivate")


if __name__=="__main__":
    unittest.main()
