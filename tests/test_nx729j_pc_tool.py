"""Operator flow with synthetic UCSI, voltage and ACM telemetry. No device access."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or shutil.which("sh", path="C:/Program Files/Git/bin")
NAME = "nx729j-pc.sh"
FIRST = ("sample gen=8 input=1 status=202a0000 uv=4870000 ua=831000 port_ms=160 input_ms=16 host_request=0\n"
         "pd_cache=ready gen=8 rdo=00000000 bc=0")
SECOND = FIRST.replace("gen=8", "gen=9").replace("input=1", "input=2")
CHECK = ("acm=checked gen=8 input=1 step=checked rail=2 page=000 fifo=2 misc=ab dma=0 pinned=0 "
         "stage=0 err=0 writes=0 scratch=0 halted=0 node=0 connects=0 resets=0 speed=255 config=0 "
         "dtr=0 open=0 events=0 setups=0 polls=0")
ACTIVE = ("acm=running gen=9 input=2 step=serial rail=2 page=000 fifo=2 misc=ab dma=2 pinned=1 "
          "stage=8 err=0 writes=48 scratch=2 halted=0 node=1 connects=1 resets=1 speed=0 config=1 "
          "dtr=0 open=0 events=19 setups=8 polls=4113")
STOPPED = (ACTIVE.replace("running", "stopped").replace("stage=8", "stage=10").replace("node=1", "node=0")
           .replace("scratch=2 halted=0", "scratch=4 halted=1"))
WATCH = ("watch=port root=9 input=2 mode=8 port=11 pair=4 rounds=2 stop=0 reason=0 "
         "inputs=0 kbd_reports=0 mouse_reports=0")
NETWORK = ("ncm=running gen=9 input=2 step=ethernet rail=2 fifo=2 misc=ab dma=2 pinned=1 stage=8 err=0 "
           "writes=499 scratch=2 halted=0 connects=1 resets=1 speed=0 config=1 alt=1 notifications=2 polls=874 "
           "node=1 unit=3 enabled=1 link=1 bps=480000000 changes=1 reason=0 rx=39 tx=41 in=22 out=21 bad=0 "
           "filtered=37 full=0 cleared=0 submitted=41 delivered=38 nobuf=0")
NET_END = (NETWORK.replace("running", "stopped").replace("stage=8", "stage=10")
           .replace("scratch=2 halted=0", "scratch=4 halted=1").replace("node=1", "node=0")
           .replace("alt=1", "alt=0").replace("enabled=1 link=1 bps=480000000", "enabled=0 link=0 bps=0"))
IFACE = ("en3: flags=8863<UP,BROADCAST,RUNNING,SIMPLEX,MULTICAST> mtu 1500\n"
         "\tether 02:4e:58:72:9a:01\n\tinet6 fe80::729:ff:fe9a:1%en3 prefixlen 64\n"
         "\tinet 169.254.72.9 netmask 0xffff0000\n\tstatus: active\n")
STUB = r"""
mock_uname() { echo Darwin; }
mock_ifconfig() {
    [ "$#" = 1 ] && [ "$1" = en3 ] || exit 88
    mock_read iface
}
mock_id() { echo "$who"; }
mock_stat() { echo "$trust"; }
mock_sleep() { :; }
mock_read() { while IFS= read -r record; do printf '%s\n' "$record"; done < "$1"; }
mock_env() {
    [ "$1" = -i ] && [ "$3" = LC_ALL=C ] && [ "$4" = /bin/sh ] && [ "$5" = ./nx729j-host.sh ] || exit 72
    shift 5
    case "$*" in
        "sample-pc-first") echo measure >> calls; mock_read first ;;
        "sample-pc-follow 8 1") echo measure >> calls; mock_read second ;;
        *) echo bad >> calls; exit 73 ;;
    esac
}
mock_sysctl() {
    case "$*" in
        "-n kern.nxncm_start") echo 0 ;;
        "-n kern.nxncm kern.nxhid_watch") echo status ;;
        "-n kern.nxncm")
            if [ -f stopped ]; then mock_read final
            elif [ -f launched ] || [ "$already" = yes ]; then mock_read result
            else echo ncm=idle; fi ;;
        "-w kern.nxncm_start=9") echo network >> calls; : > launched; [ "$deny" = no ] ;;
        "-n kern.nxacm_check"|"-n kern.nxacm_start"|"-n kern.nxacm_stop") echo 0 ;;
        "-w kern.nxacm_check=8") echo check >> calls; : > checked ;;
        "-w kern.nxacm_start=9") echo start >> calls; : > launched; [ "$deny" = no ] ;;
        "-w kern.nxacm_stop=9") echo stop >> calls; : > stopped ;;
        "-n kern.nxhid_watch")
            if [ -f launched ]; then mock_read lease; else echo "$before"; fi ;;
        "-n kern.nxacm")
            if [ -f stopped ]; then mock_read final
            elif [ -f launched ]; then
                if [ ! -f initial ]; then : > initial; echo 'acm=checking gen=9'; else mock_read result; fi
            elif [ -f checked ]; then mock_read proof
            else exit 74; fi ;;
        "-n kern.nxacm kern.nxhid_watch") echo status ;;
        *) echo bad >> calls; exit 71 ;;
    esac
}
"""


@unittest.skipUnless(SH, "requires sh")
class PcTool(unittest.TestCase):
    def run_model(self, cmd="start", calls="measure check measure start", accept=False,
                  first=FIRST, second=SECOND, proof=CHECK, result=ACTIVE, lease=WATCH, final=STOPPED, iface=IFACE, **settings):
        source = (ROOT/"scripts"/NAME).read_text(encoding="ascii")
        for name in ("/usr/bin/uname", "/usr/bin/id", "/usr/bin/stat", "/usr/bin/env", "/usr/sbin/sysctl", "/bin/sleep", "/sbin/ifconfig"):
            source = source.replace(name, "mock_"+Path(name).name)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as root:
            for name, value in ((NAME, STUB+source), ("calls", ""), ("first", first), ("second", second),
                                ("proof", proof), ("result", result), ("lease", lease), ("final", final), ("iface", iface),
                                ("nx729j-host.sh","exit 76")):
                (Path(root)/name).write_bytes((value+"\n" if value else "").encode("ascii"))
            env = dict(os.environ, trust="0:755", who="0", deny="no", already="no", before="watch=off")
            proc = subprocess.run([SH,NAME,*cmd.split()],text=True,capture_output=True,cwd=root,timeout=20,
                                  env=dict(env, **settings))
            self.assertEqual((Path(root)/"calls").read_text().splitlines(),calls.split(),proc.stderr)
            self.assertNotIn("private",proc.stdout+proc.stderr)
            self.assertEqual(proc.returncode==0,accept,proc.stderr)
            return proc.stdout

    def test_start_or_check(self):
        self.assertIn("acm=configured gen=9 input=2 mbps=480 node=1",self.run_model(accept=True))
        self.assertIn("mbps=12",self.run_model(accept=True,result=ACTIVE.replace("speed=0","speed=3")))
        self.assertIn("misc=a9",self.run_model(accept=True,result=ACTIVE.replace("=ab","=a9"),
                                             proof=CHECK.replace("=ab","=a9")))
        self.assertIn("acm=checked",self.run_model("check","measure check",True))
        self.run_model("status","",True,who="501")
        self.run_model(deny="yes")

    def test_cable_network(self):
        flow="measure check measure network"
        out=self.run_model("network",flow,True,result=NETWORK)
        self.assertIn("interface=en3 mbps=480 ipv4=169.254.72.9 ipv6=fe80::729:ff:fe9a:1",out)
        slow=NETWORK.replace("speed=0","speed=3").replace("bps=480000000","bps=12000000")
        self.assertIn("mbps=12",self.run_model("network",flow,True,result=slow))
        self.run_model("network","",who="501")
        self.run_model("network","",already="yes")
        self.run_model("network","measure",first=FIRST.replace("4870000","4652000"))
        self.run_model("network","measure check measure",second=SECOND.replace("gen=9","gen=10"))
        self.run_model("network",flow,result=NETWORK,deny="yes")
        self.run_model("net-status","",True,who="501")
        self.run_model("net-stop 9","stop",True,already="yes",result=NETWORK,final=NET_END)
        self.run_model("net-stop 9","stop",already="yes",result=NETWORK,final=NET_END.replace("link=0","link=1"))
        self.run_model("net-stop 9","",already="yes",result=NETWORK.replace("gen=9","gen=7"))

    def test_cable_rejects_stale_or_aliased_devices(self):
        fail="measure check measure network stop"
        for old,new in (("node=1","node=2"),("bps=480000000","bps=12000000"),("gen=9","gen=3"),
                        ("input=2","input=4"),("misc=ab","misc=a9"),("unit=3","unit=0"),("err=0","err=1"),
                        ("in=22","in=00"),("rx=39","rx=10"),("node=1","node=4294967296"),
                        ("unit=3","unit=3 unit=1"),("delivered=38","delivered=unknown")):
            self.run_model("network",fail,result=NETWORK.replace(old,new))
        self.run_model("network",fail,result=NETWORK+"\nprivate")
        self.run_model("network",fail,result=NETWORK,lease=WATCH.replace("pair=4","pair=5"))
        self.run_model("network",fail,result=NETWORK,iface=IFACE.replace("9a:01","9a:02"))
        self.run_model("network",fail,result=NETWORK,iface=IFACE.replace("en3","en0"))

    def test_stop(self):
        self.assertIn("halted=1",self.run_model("stop 9","stop",True))
        self.run_model("stop 9","stop",final=STOPPED.replace("scratch=4","scratch=2"))
        self.run_model("stop 9","stop",final=STOPPED.replace("gen=9","gen=8"))
        for cmd in ("", "unexpected", "stop", "stop 3","stop 09","stop 2147483648","start 8"):
            self.run_model(cmd,"")

    def test_consent(self):
        self.run_model(calls="",trust="0:775")
        self.run_model(calls="",who="501")
        self.run_model(calls="",before="watch=live")
        for old,new in (("202a","002a"),("202a","202b"),("202a","406b"),("4870000","4749999"),
                        ("4870000","5250001"),("831000","-1"),("bc=0","bc=1"),("=00000000","=1304b12c"),
                        ("input_ms=16","input_ms=160"),("host_request=0","host_request=1")):
            self.run_model(first=FIRST.replace(old,new),calls="measure")
        self.run_model(first=FIRST+"\nprivate",calls="measure")

    def test_independent_evidence(self):
        for old,new in (("pinned=0","pinned=1"),("fifo=2","fifo=-10"),("writes=0","writes=1"),
                        ("misc=ab","misc=2b"),("gen=8","gen=7"),("input=1","input=2")):
            self.run_model(proof=CHECK.replace(old,new),calls="measure check")
        for old,new in (("gen=9","gen=11"),("input=2","input=1"),("4870000","4500000"),("bc=0","bc=2")):
            self.run_model(second=SECOND.replace(old,new),calls="measure check measure")

    def test_no_restart_on_failure(self):
        for old,new in (("gen=9","gen=8"),("speed=0","speed=4"),("err=0","err=2"),
                        ("scratch=2","scratch=1"),("misc=ab","misc=a9"),("dma=2","dma=1"),
                        ("connects=1","connects=0")):
            self.run_model(result=ACTIVE.replace(old,new),calls="measure check measure start stop")
        self.run_model(result=ACTIVE+"\nprivate",calls="measure check measure start stop")
        self.run_model(lease=WATCH.replace("mode=8","mode=7"),calls="measure check measure start stop")
