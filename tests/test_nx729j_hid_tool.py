"""Run the bounded USB2 input tool using a fake read cache and trusted sampler."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SH=shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE=(ROOT/"scripts/nx729j-hid.sh").read_text(encoding="ascii")
IDLE=("host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 "
      "value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0")
PASS=("audit=pass gen=15 input=4 step=handoff rail=2 page=000 phy=3 err=0 "
      "reg=0013905c value=00000000 writes=0 dma=0")
OTG=PASS+" otg=cc2"
EVENT=("events gen=15 basic=1 ports=1 enabled=1 indications=9 confirmed=9 last_gen=14 last_status=403d5804 "
       "cci=20000000 reads=3 bells=2 busy=0 diagnostic=0 features=0000 am_count=2")
PAN="pan=listening wait=0 notices=0 confirmed=0 err=0"
BAT="phase=6 percent=85 usb=0 details=1 status=2 uv=8297000 ua=-250000 decic=302"
CC=("typec st=2 attached=yes cc=cc2 power=source vbus=unknown data=unknown dp=inactive "
    "ucsi=1/403d0000 model=5147 kind=02ae sink=00 sm=b9 misc=cb peer=rd-open src=08 "
    "eusb=unforced rep=0b0e/80/80/00/00 ccmode=source term=rd-open sm_e0=a0 misc_bit7_raw=1 "
    "in11=1 cc_match=1 ucsi_gen=15 tune=08/03/05 profile=linux path=blocked gate=cc usb2=0 usb3=0")
PORT="ucsi=ready gen=15 version=0110 status=403d0000 age_ms=187 window_ms=3900"
INPUT="usb_input=ready gen=4 uv=5084000 ua=0 age_ms=81 window_ms=3900"
SAMPLE="sample gen=16 input=5 status=403d0000 uv=5084000 ua=0 port_ms=112 input_ms=6 host_request=0"
HUB=("host=hub gen=16 step=hub input=5 rail=2 page=000 dma=2 pinned=1 phy=10 err=0 reg=0a600044 "
     "value=00000001 writes=32 repeater=2 xhc=25 result=15 completions=10 halted=1 mbps=480 config=1 "
     "hid=1 inputs=2 input_err=0 unresolved=0 kbd_reports=0 mouse_reports=3")
KEYS=("-n kern.nxhid_start kern.nxhost kern.nxhost_audit kern.nxadsp_start kern.nxglink_start "
      "kern.nxbat_publish kern.nxucsi_start kern.nxucsi_events kern.nxpan kern.nxbat kern.nxucsi "
      "kern.nxusbinput kern.nxalt kern.nxbat kern.nxpan kern.nxucsi_events kern.nxucsi_start "
      "kern.nxhost_audit kern.nxhost")
CC_READ="-w kern.nxprobe=2"
TRIAL="-w kern.nxhid_start=16"
PIN_D=("alt=dp-hpd-low port=0 events=4 age_ms=1440 orientation=reverse svid=ff01 mux=3 "
       "pin=4 hpd=0 irq_event=0 dp_mux_lanes=2 aux_target=reverse gate=hpd-low "
       "gen=15 qmp_plan=usb3-dp2 usb_data=host qmp_gen=15 applied=0")
PIN_C=PIN_D.replace("mux=3 pin=4","mux=2 pin=3").replace("lanes=2","lanes=4").replace("usb3-dp2","dp4")
PD_CC=(CC.replace("403d","406b").replace("source","sink")
       .replace("vbus=unknown data=unknown","vbus=present data=host")
       .replace("sink=00 sm=b9 misc=cb","sink=08 sm=39 misc=ab")
       .replace("rd-open","rp-default").replace("src=08","src=00")
       .replace("blocked gate=cc usb2=0","pd-host gate=ok usb2=1"))

# Use the actual sibling after the simulated 4 s expiry. The pre-audit CC
# (gen 14) cannot be reused. The new observation (gen 15) must remain
# pinned while the sampler advances UCSI to gen 16 and USBIN to pair 5.
OTG_STUB=r"""
uname() { echo Darwin; }
id() { echo 0; }
stage=0
fake_telemetry() {
    case "$*" in
        '-n kern.nxbat') echo "$bat" ;;
        '-w kern.nxucsi_start=1') echo "$*" >&3; stage=1 ;;
        '-n kern.nxucsi_start') echo 3 ;;
        '-w kern.nxusbinput_query=1') echo "$*" >&3; stage=2 ;;
        '-n kern.nxusbinput') echo "$next_input" ;;
        '-n kern.nxhost kern.nxadsp_start '*)
            i="usb_input=expired gen=4 err=0 window_ms=4200"
            e=$event; p="ucsi=expired gen=15 version=0110 err=0 window_ms=4200"
            if [ "$stage" != 0 ]; then e=$next_event; p=$next_port; fi
            if [ "$stage" = 2 ]; then i=$next_input; fi
            printf '%s\n' "$host" 3 3 3 3 "$pan" "$e" "$bat" "$cc" "$p" "$i" "$bat" "$e" "$pan" 3 3 "$host" ;;
        *) echo unexpected >&3; exit 94 ;;
    esac
}
"""

# A powered hub uses the existing sample-input path. A new GET may
# invalidate the ready previous input but must preserve its serial.
PD_STUB=r"""
uname() { echo Darwin; }
id() { echo 0; }
stage=0
fake_telemetry() {
    case "$*" in
        '-n kern.nxbat') echo "$bat" ;;
        '-w kern.nxucsi_start=1') echo "$*" >&3; stage=1 ;;
        '-n kern.nxucsi_start') echo 3 ;;
        '-w kern.nxusbinput_query=1') echo "$*" >&3; stage=2 ;;
        '-n kern.nxusbinput') echo "$next_input" ;;
        '-n kern.nxpd_contract') echo "pd_cache=ready gen=16 version=0110 status=406b0000 age_ms=187 rdo=12340000 bc=2" ;;
        '-n kern.nxhost kern.nxadsp_start '*)
            i=$input; e=$event; p=$port
            if [ "$stage" != 0 ]; then e=$next_event; p=$next_port; i="usb_input=expired gen=4 err=0 window_ms=3900"; fi
            if [ "$stage" = 2 ]; then i=$next_input; fi
            printf '%s\n' "$host" 3 3 "$e" 3 "$pan" "$bat" "$p" "$i" "$pan" 3 "$e" ;;
        *) echo unexpected >&3; exit 94 ;;
    esac
}
"""

MOCK=r"""
exec 3>&2
fake_uname() { echo "$platform"; }
fake_id() { echo "$uid"; }
fake_stat() {
    case "$3" in
        .) echo "$dir_mode" ;;
        ./nx729j-hid.sh) echo "$test_mode" ;;
        ./nx729j-otg.sh|./nx729j-host.sh|./nx729j-hid-watch.inc) echo "$helper_mode" ;;
        *) echo unexpected >&3; exit 83 ;;
    esac
}
stage=0
ticks=0
fake_ioreg() {
    [ "$*" = "-p IOService -r -n nx729j-physical-usb2 -w0" ] || exit 73
    echo '+-o nx <class NxNativeController, id 1>'
    echo '+-o input <class NxNativePort, id 2>'
    echo '+-o private_string <class IOUSBHostDevice, id 3>'
    echo '+-o intf <class IOUSBHostInterface, id 4>'
    echo '+-o private_string <class IOUSBHostDevice, id 5>'
    echo '+-o intf <class IOUSBHostInterface, id 6>'
    if [ "${fault-}" != native_no_hid ]; then echo '+-o input <class IOUSBHostHIDDevice, id 7>'; fi
}
fake_sleep() {
    case "$1" in
        4) [ "$stage" = 1 ] && : > drained ;;
        0.10) ticks=$((ticks+1)) ;;
        *) echo unexpected >&3; exit 84 ;;
    esac
}
fake_sysctl() {
    echo "$*" >&3
    [ "$*" != "$deny" ] || return 1
    case "$*" in
        "$keys"|"$keys kern.nxtypec")
            case "$stage" in
                0) [ "$*" = "$keys" ] || exit 85 ;;
                1) [ "$*" = "$keys kern.nxtypec" ] || exit 86 ;;
                2) [ -f measured ] || exit 87
                   event=$next_event; input=$next_input; port=$next_port; bat=$next_bat; cc=$next_cc
                   audit=$next_audit; alt=$next_alt ;;
                *) echo unexpected >&3; exit 88 ;;
            esac
            printf '%s\n' "$gate" "$host" "$audit" 3 3 3 3 "$event" "$pan" "$bat" "$port" "$input" "$alt" \
                "$bat" "$pan" "$event" 3 "$audit" "$host"
            if [ "$stage" != 0 ]; then echo "$cc"; fi ;;
        '-w kern.nxprobe=2') stage=$((stage+1)) ;;
        '-w kern.nxhid_keep=16') [ "$stage" = 2 ] || exit 94; : > armed ;;
        '-n kern.nxhid_watch')
            [ -f armed ] || exit 94
            if [ "$stage" = 2 ]; then
                echo "watch=armed root=16 input=5 mode=$watch_mode port=16 pair=5 rounds=0 stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0"
            else
                [ "$stage" = 3 ] || exit 94
                echo "watch=input root=16 input=5 mode=$watch_mode port=19 pair=8 rounds=3 stop=0 reason=0 inputs=1 kbd_reports=3 mouse_reports=0"
            fi ;;
        '-w kern.nxhid_keep=0') [ "$stage" = 3 ] && [ -f armed ] || exit 89; stage=4 ;;
        '-n kern.nxnative_start') echo 0 ;;
        '-n kern.nxnative_outlets') echo 0 ;;
        '-w kern.nxnative_outlets=16') [ "$stage" = 2 ] || exit 89; stage=3 ;;
        '-n kern.nxnative')
            if [ "$stage" = 3 ]; then echo "native=running gen=16 phase=9 err=0 port=1 claims=3 devices=3 active=3 pipes=5 pending=2 requests=20 completed=18 aborted=0 denied=0 route_err=0 route=00000000 speed=0 unsupported=2 setup=8006 ports=${native_ports-4} addressed=2 isolated=0 selected=2 input=1 lost=0 controls=12 bitmap=1 blocked=2 stale=0 keys=0 mouse=2"
            else echo "native=idle gen=0 phase=0 err=0 port=0"; fi ;;
        '-w kern.nxnative_start=16') [ "$stage" = 2 ] || exit 89; stage=3 ;;
        '-n kern.nxhid_outlets') echo 0 ;;
        '-w kern.nxhid_outlets=16'|'-w kern.nxhid_start=16') [ "$stage" = 2 ] || exit 89; stage=3 ;;
        '-n kern.nxhost')
            [ "$stage" = 3 ] || exit 90
            if [ "$ticks" -ge "$delay" ]; then echo "$result"
            elif [ "$ticks" = 0 ]; then echo host=busy
            else echo "$running"; fi ;;
        *) echo unexpected >&3; exit 91 ;;
    esac
}
"""

@unittest.skipUnless(SH,"requires POSIX sh")
class HidTool(unittest.TestCase):
    def check(self,n,rc=1,args=("test-otg",),sample=None,helper_exit=0,missing=False,dp=False,chain=False,**opts):
        physical=args in (("native-hub",),("native-hub","--enable-port-power"))
        pd=physical or args in (("test-hub",),("keep-hub",),("keep-hub-ports",))
        helper,action=("nx729j-host.sh","sample-input") if pd else ("nx729j-otg.sh","source-sense")
        env=dict(keys=KEYS,platform="Darwin",uid="0",dir_mode="0:755",test_mode="0:0644",helper_mode="0:600",
                 gate="0",host=IDLE,audit=OTG,pan=PAN,event=EVENT,bat=BAT,port=PORT,input=INPUT,cc=CC,
                 alt="alt=no-events port=0 events=0",result=HUB,deny="",delay="0",LEAK_ME="poison",
                 running=IDLE.replace("idle gen=0","running gen=16"))
        data=SAMPLE
        if pd:
            status="406b" if dp else "402b"
            data=SAMPLE.replace("403d",status)+"\npd_cache=ready gen=16 rdo=12340000 bc=2"
            env.update(audit=PASS,bat=BAT.replace("usb=0","usb=1"),event=EVENT.replace("403d",status),
                       port=PORT.replace("403d",status),cc=PD_CC.replace("406b",status))
            if dp:
                env.update(pan=PAN.replace("=0 confirmed=0","=4 confirmed=4"),
                           alt=PIN_C if dp=="c" else PIN_D)
                if dp!="c":env["cc"]=env["cc"].replace("usb3=0","usb3=1")
        env.update(opts)
        for name in ("event","cc","bat","audit","port","input","alt"):
            row=env[name]
            if name not in ("audit","bat"):
                row=row.replace("gen=15","gen=16").replace("gen=4 ","gen=5 ")
            env.setdefault("next_"+name,row)
        source=SOURCE
        for cmd in ("uname","id","stat","sleep","sysctl"):
            prefix="/usr/sbin/" if cmd=="sysctl" else "/bin/" if cmd=="sleep" else "/usr/bin/"
            source=source.replace(prefix+cmd,"fake_"+cmd)
        self.assertNotIn("/usr/sbin/sysctl",source)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as temp:
            folder=Path(temp)/"hid kit"
            folder.mkdir()
            path=folder/"nx729j-hid.sh"
            path.write_bytes((MOCK+source).encode("ascii"))
            watch=(ROOT/"scripts/nx729j-hid-watch.inc").read_text("ascii")
            (folder/"nx729j-hid-watch.inc").write_bytes(watch.replace("/usr/sbin/sysctl","fake_sysctl")
                .replace("/usr/sbin/ioreg","fake_ioreg").replace("/bin/sleep","fake_sleep").encode("ascii"))
            if not missing:
                script=f"""[ "$#" = 1 ] && [ "$1" = {action} ] && [ "$0" = ./{helper} ] &&
    [ -z "$LEAK_ME$CDPATH" ] && [ "$LC_ALL" = C ] || {{ echo unexpected >&3; exit 92; }}
[ "$1" != source-sense ] || [ -f drained ] || {{ echo unexpected >&3; exit 93; }}
[ "$1" != sample-input ] || [ ! -f drained ] || {{ echo unexpected >&3; exit 94; }}
echo "$1" >&3
: > measured
printf '%s\\n' {shlex.quote(data if sample is None else sample)}
exit {helper_exit}
"""
                if chain:
                    vals=("host","bat","event","next_event","pan","cc","port","input","next_port","next_input")
                    sibling=(ROOT/"scripts"/helper).read_text(encoding="ascii")
                    script=script.split(": > measured")[0]+": > measured\n"
                    script+="".join(k+"="+shlex.quote(env[k])+"\n" for k in vals)
                    script+=(PD_STUB if pd else OTG_STUB)+sibling.replace("/usr/sbin/sysctl","fake_telemetry")
                (folder/helper).write_bytes(script.encode("ascii"))
            p=subprocess.run([SH,"hid kit/"+path.name,*args],cwd=temp,text=True,capture_output=True,
                             env=dict(os.environ,**env),timeout=25)
        self.assertNotIn("unexpected",p.stderr)
        expect=[CC_READ,action,CC_READ,TRIAL][:n]
        if n==4 and args==("keep-hub-ports",): expect[3]="-w kern.nxhid_outlets=16"
        if n==4 and physical: expect[3]="-w kern.nxnative_start=16" if len(args)==1 else "-w kern.nxnative_outlets=16"
        if n==4 and (physical or args in (("keep-hub",),("keep-otg",),("keep-hub-ports",))): expect.insert(3,"-w kern.nxhid_keep=16")
        if chain:expect[2:2]=["-w kern.nxucsi_start=1","-w kern.nxusbinput_query=1"]
        if n==4 and physical and rc==1: expect.append("-w kern.nxhid_keep=0")
        calls=[s for s in p.stderr.splitlines() if s.startswith("-w ") or s in ("source-sense","sample-input")]
        self.assertEqual((p.returncode,calls),(rc,expect),p.stderr)
        if n<4:self.assertEqual(p.stdout,"")
        return p.stdout

    def test_native(self):
        out=self.check(4,0,args=("native-hub",))
        self.assertIn("hid_services=1",out)
        self.assertNotIn("private_string",out)
        self.assertIn("ports=30 ",self.check(4,0,args=("native-hub",),native_ports="30"))
        self.check(4,1,args=("native-hub",),native_ports="31")
        self.check(0,2,args=("native-otg",))
        self.check(0,2,args=("native-hub-ports",))
        self.check(4,0,args=("native-hub","--enable-port-power"))
        self.check(4,1,args=("native-hub","--enable-port-power"),native_ports="31")
        self.check(0,2,args=("keep-otg","--enable-port-power"))
        self.check(0,2,args=("native-hub","--enable"))
        self.check(0,2,args=("native-hub","--enable-port-power","--enable-port-power"))

    def test_short_usb2_trial(self):
        self.check(0,2,args=("keep-otg-ports",))
        for cmd in ("keep-otg","keep-hub","keep-hub-ports"):
            self.assertIn("rounds=3",self.check(4,0,args=(cmd,)))
        self.assertEqual(SOURCE.count("nxhid_start="),1)
        self.assertNotIn("nxhost_start",SOURCE)
        self.assertNotIn("nxhost_audit_start",SOURCE)
        self.assertEqual(self.check(4,0,delay="2"),HUB+"\n")
        reversed_cc=CC.replace("cc=cc2","cc=cc1").replace("misc=cb","misc=c9").replace("in11=1","in11=0")
        self.check(4,0,audit=OTG.replace("cc2","cc1"),cc=reversed_cc)
        for dp in (False,True):
            self.check(4,0,args=("test-hub",),dp=dp)

    def test_direct_unit_load(self):
        direct=(HUB.replace("host=hub","host=direct").replace("step=hub","step=direct")
                .replace("result=15","result=22").replace("mbps=480","kbps=1500"))
        self.assertEqual(self.check(4,0,result=direct),direct+"\n")
        self.check(4,0,result=direct.replace("kbps=1500","kbps=12000"))
        self.check(4,args=("test-hub",),result=direct)
        for old,bad in (("kbps=1500","kbps=1000"),("kbps=1500","mbps=12"),("result=22","result=15"),
                        ("step=direct","step=hub"),("halted=1","halted=0"),("unresolved=0","unresolved=1")):
            self.check(4,result=direct.replace(old,bad))
        for n in ("0","3","8"):
            self.check(4,result=direct.replace("inputs=2","inputs="+n))

    def test_real_otg_sampler(self):
        self.assertEqual(self.check(4,0,chain=True),HUB+"\n")

    def test_real_pd_sampler_without_expiry_delay(self):
        for pin in ("c","d"):
            cc=PD_CC if pin=="c" else PD_CC.replace("usb3=0","usb3=1")
            lanes="occupied" if pin=="c" else "shared"
            self.check(4,0,args=("test-hub",),dp=pin,chain=True,
                       cc=cc+f" dp_sig=low dp_pin={pin} dp_dpair=independent dp_ss={lanes}",
                       next_alt=(PIN_C if pin=="c" else PIN_D).replace("gen=15","gen=16").replace("1440","1900"))

    def test_pin_c_stale_or_mixed_records(self):
        def check(n,**kw):
            self.check(n,args=("test-hub",),dp="c",**kw)
        # The real 4.518 V trace is below the test threshold, even if
        # the notification is otherwise correct and appears fresh.
        check(0,input=INPUT.replace("5084000 ua=0","4518000 ua=1584000"))
        for token,replacement in (("mux=2","mux=3"),("pin=3","pin=4"),("lanes=4","lanes=2"),
                                  ("dp4","usb3-dp2"),("hpd=0","hpd=1"),("irq_event=0","irq_event=1"),
                                  ("svid=ff01","svid=0000"),("applied=0","applied=1"),("events=4","events=3"),
                                  ("1440","28000"),("1440","187"),("aux_target=reverse","aux_target=normal"),
                                  ("usb_data=host","usb_data=device"),("qmp_gen=15","qmp_gen=14")):
            with self.subTest(token=token):check(0,alt=PIN_C.replace(token,replacement))
        check(1,alt=PIN_C.replace("reverse","normal"))
        for key,bad in (("usb3=0","usb3=1"),("usb2=1","usb2=0"),("path=pd-host","path=blocked"),
                        ("gate=ok","gate=pending")):
            check(1,cc=PD_CC.replace(key,bad))
        for changed in (PIN_D,PIN_C.replace("1440","1200"),PIN_C.replace("1440","30000"),
                        PIN_C.replace("reverse","normal"),PIN_C.replace("hpd=0","hpd=1")):
            with self.subTest(changed=changed):
                check(3,next_alt=changed.replace("gen=15","gen=16"))

    def test_manual_fresh_and_trusted(self):
        for args in ((),("test-otg","5"),("start",)):
            self.check(0,2,args=args)
        for case in (dict(uid="501"),dict(platform="Linux"),dict(dir_mode="0:775"),dict(helper_mode="501:755"),
                     dict(missing=True),dict(gate="1"),dict(audit=PASS),dict(audit=OTG.replace("pass","blocked")),
                     dict(audit=OTG.replace("gen=15","gen=14")),dict(host=HUB),dict(port=PORT.replace("ready","expired")),
                     dict(event=EVENT.replace("confirmed=9","confirmed=8")),dict(pan=PAN.replace("wait=0","wait=1")),
                     dict(input=INPUT.replace("5084000","8502000")),dict(bat=BAT.replace("85","19"))):
            with self.subTest(case=case):self.check(0,**case)

    def test_stale_cc_and_measurement(self):
        for cc in (CC.replace("gen=15","gen=14"),CC.replace("in11=1","in11=0"),CC+" vconn_oc=1"):
            self.check(1,cc=cc)
        self.check(1,deny=CC_READ)
        self.check(2,helper_exit=1)
        for bad in (SAMPLE+"\n",SAMPLE.replace("16","15"),SAMPLE.replace("input=5","input=6"),
                    SAMPLE.replace("5084000","4749999"),SAMPLE.replace("5084000","5250001"),
                    SAMPLE.replace("ua=0","ua=1"),SAMPLE.replace("403d","406b")):
            with self.subTest(sample=bad):self.check(2,sample=bad)
        for case in (dict(next_cc=CC),dict(next_bat=BAT.replace("302","421")),dict(next_bat=BAT.replace("302","49")),
                     dict(next_input=INPUT),dict(next_audit=OTG+"\n"),dict(next_alt="alt=dp-hpd-high"),
                     dict(next_event=EVENT.replace("gen=15","gen=16").replace("=9 ","=10 "))):
            with self.subTest(case=case):self.check(3,**case)

    def test_no_retry_and_no_claim_without_inputs(self):
        self.check(4,deny=TRIAL)
        for row in (HUB.replace("gen=16","gen=17"),HUB.replace("input=5","input=6"),
                    HUB.split(" kbd_reports=")[0],HUB.replace("kbd_reports=0","kbd_reports=-1"),
                    HUB.replace("mouse_reports=3","mouse_reports=4294967296"),
                    HUB.split(" hid=")[0],HUB+"\nUNVERIFIED"):
            self.assertEqual(self.check(4,result=row),"")
        for row in (HUB.replace("inputs=2","inputs=0"),HUB.replace("input_err=0","input_err=3"),
                    HUB.replace("unresolved=0","unresolved=1"),HUB.replace("host=hub","host=retained")):
            self.assertEqual(self.check(4,result=row),row+"\n")
