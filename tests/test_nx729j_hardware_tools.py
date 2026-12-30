"""Exercise the user tools without a phone and without privileged writes."""
from pathlib import Path
import os
import plistlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
NODE = os.environ.get("NODE") or shutil.which("node")


class Controls(unittest.TestCase):
    @unittest.skipUnless(SHELL, "sh required")
    def test_ac_sync_is_bounded_and_stops_on_first_failure(self):
        source = (ROOT / "scripts/nx729j-ac-sync.sh").read_text(encoding="utf8")
        fixture = r"""
ident() { echo "$user"; }
pause() { test "$1" = 2; }
first() { IFS= read -r one && echo "$one"; }
power() {
    test "$*" = "-g batt" || exit 90
    case "$count" in
        1) echo 'private' ;;
        2|3|4|5|6) echo "Now drawing from 'AC Power'" ;;
        *) echo "Now drawing from 'Battery Power'" ;;
    esac
    echo private
}
ctl() {
    case "$*" in
        '-n kern.nxbat_start') echo "$armed" ;;
        '-n kern.nxbat_publish') echo 0 ;;
        '-n kern.nxacsync')
            case "$count" in 0|1|5) echo -1;; 2|3|4) echo 1;; *) echo 0;; esac ;;
        '-w kern.nxacsync=1')
            count=$((count+1))
            echo sample >&2
            test "$count" != "$fail" ;;
        *) exit 90 ;;
    esac
}
count=0
"""
        cmd = self.mock_script(fixture, source.replace("/usr/bin/id", "ident")
                               .replace("/bin/sleep", "pause").replace("/usr/sbin/sysctl", "ctl")
                               .replace("/usr/bin/pmset", "power").replace("/usr/bin/head", "first"))
        for uid, armed, fail, n in ((501,0,0,0), (0,1,0,0), (0,0,3,3), (0,0,0,30)):
            result = subprocess.run(cmd, env=dict(os.environ, user=str(uid), armed=str(armed), fail=str(fail)),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode == 0, n == 30)
            self.assertEqual(result.stderr.splitlines(), ["sample"]*n)
            if n == 30:
                self.assertNotIn("private", result.stdout)
                self.assertEqual(result.stdout.splitlines()[0], "sample=1 input=pending pmset=unknown")
                self.assertEqual(result.stdout.splitlines()[1], "sample=2 input=usb pmset=ac")
                self.assertEqual(result.stdout.splitlines()[5], "sample=6 input=battery pmset=ac")
                self.assertEqual(result.stdout.splitlines()[-1], "sample=30 input=battery pmset=battery")

    def mock_script(self, fixture, source):
        # A long -c argument can be truncated by Git for Windows sh.exe.
        folder = tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None)
        self.addCleanup(folder.cleanup)
        path = Path(folder.name) / "mock.sh"
        path.write_bytes((fixture + source).encode("utf8"))
        return [SHELL, str(path)]

    @unittest.skipUnless(NODE, "node for Accessibility Keyboard checks")
    def test_keyboard_console_ownership_and_agent(self):
        js = (ROOT / "scripts/nx729j-keyboard.js").read_text(encoding="utf8")
        subprocess.run([NODE, "-e", js + """
const assert = require('node:assert/strict');
let uid = 501, owner = 501, effective = 501, enabled = false, active = false;
let writes = 0, starts = 0, switchUser = false, persist = true;
const ObjC = {import(){}, bindFunction(){}, unwrap:x=>x};
const $ = {
    getuid:()=>uid, geteuid:()=>effective,
    NSFileManager:{defaultManager:{attributesOfItemAtPathError(path) {
        assert.equal(path,"/dev/console");
        return {objectForKey:()=>owner};
    }}},
    NSBundle:{bundleWithPath:()=>({load:true})},
    NSRunningApplication:{runningApplicationsWithBundleIdentifier(name) {
        assert.equal(name,"com.apple.inputmethod.AssistiveControl");
        return {count:active?1:0};
    }},
    UAVirtualKeyboardIsEnabled:()=>enabled,
    UAVirtualKeyboardSetEnabled(value) {
        assert.equal(value,true); writes++; enabled=persist;
        if (switchUser) owner=502;
    },
    NSThread:{sleepForTimeInterval(){}},
    NSTask:{alloc:{init:{get launch(){
        assert.equal(this.launchPath,"/bin/launchctl");
        assert.deepEqual(this.arguments,["kickstart","gui/501/com.apple.AssistiveControl"]);
        active=true; starts++;
    },terminationStatus:0}}}
};
assert.equal(run([]),"keyboard enabled=0 agent=0");
assert.equal(run(["status"]),"keyboard enabled=0 agent=0");
assert.throws(()=>run(["hide"]));
assert.throws(()=>run(["show","show"]));
owner=502; assert.throws(()=>run(["show"]));
owner=501; effective=0; assert.throws(()=>run(["show"]));
uid=owner=0; assert.throws(()=>run(["show"]));
assert.equal(writes+starts,0);
uid=owner=effective=501; persist=false; assert.throws(()=>run(["show"]));
persist=true; switchUser=true; assert.throws(()=>run(["show"]));
assert.equal(starts,0);
owner=501; switchUser=false; enabled=false; writes=0;
assert.equal(run(["show"]),"keyboard enabled=1 agent=1");
assert.equal(run(["show"]),"keyboard enabled=1 agent=1");
assert.equal(writes,1); assert.equal(starts,1);
"""], check=True)

    @unittest.skipUnless(SHELL, "requires sh")
    def test_power_queries_are_single_and_fresh(self):
        tool = (ROOT / "scripts/nx729j-power.sh").read_text(encoding="utf8")
        fixture = r"""
id() { echo "$uid_ans"; }
uname() { echo "$platform_ans"; }
stage=before
sleep() {
    [ "$1" = 1 ] || exit 97
    case "$stage" in sent) stage=running ;; running) stage=done ;; esac
}
sysctl() {
    case "$*" in
        "-w kern.nxpower_query=$num") echo sent >&2; stage=sent; [ "$busy" = 0 ] ;;
        "-n kern.nxpower")
            case "$stage" in
                before) echo "$initial" ;;
                sent) echo "$pending" ;;
                running) echo "$inflight" ;;
                done) echo "$final" ;;
            esac ;;
        *) echo unexpected >&2; exit 98 ;;
    esac
}
"""
        command = self.mock_script(fixture, tool)
        idle = "power=idle gen=1 field=0 blocked=00 err=0 window_ms=5000"
        ready = "power=ready gen=2 field=1 blocked=00 raw=-155 age_ms=190 window_ms=0"
        def run(ok=False, sent=True, args=("usb-temp",), num=1, **changes):
            values = dict(uid_ans="0", platform_ans="Darwin", num=str(num), busy="0", initial=idle,
                          pending=f"power=pending gen=1 field={num} blocked=00 err=0 window_ms=0",
                          inflight=f"power=running gen=2 field={num} blocked=00 err=0 window_ms=0",
                          final=ready.replace("field=1",f"field={num}").replace("-155","25"))
            values.update(changes)
            p = subprocess.run([*command, *args], text=True, env=dict(os.environ, **values),
                               capture_output=True, timeout=10)
            self.assertEqual(p.returncode == 0, ok, p.stderr)
            self.assertNotIn("unexpected", p.stderr)
            self.assertEqual(p.stderr.splitlines().count("sent"), int(sent))
            self.assertEqual(p.stdout.strip(), values["final"] if ok else "")
        for i,key in enumerate(("usb-temp","cycles","pmic","smb1","smb2","delta","usb-present","usb-type"),1):
            run(ok=True, args=(key,), num=i)
        for args in ((), ("1",), ("usb-temp","cycles"), ("force",)):
            run(sent=False, args=args)
        run(sent=False, uid_ans="501")
        run(sent=False, platform_ans="Linux")
        for bad in ("", idle.replace("5000","499"), idle.replace("5000","5001"),
                    idle.replace("00 err","01 err"), idle.replace("gen=1","gen=4294967295"),
                    idle.replace("idle","offline"), idle.replace("idle","ready"), idle+"\n",
                    idle.replace("gen=1","gen=01"), idle.replace("err=0","err=3")):
            run(sent=False, initial=bad)
        run(ok=True, initial="power=failed gen=1 field=8 blocked=80 err=5 window_ms=5000",
            pending="power=pending gen=1 field=1 blocked=80 err=0 window_ms=0",
            inflight="power=running gen=2 field=1 blocked=80 err=0 window_ms=0",
            final=ready.replace("blocked=00", "blocked=80"))
        run(ok=True, final=ready)
        run(busy="1")
        run(pending="power=pending gen=2 field=1 blocked=00 err=0 window_ms=0")
        run(inflight="power=running gen=2 field=7 blocked=00 err=0 window_ms=0")
        for bad in (ready.replace("gen=2","gen=1"), ready.replace("age_ms=190","age_ms=4000"),
                    ready.replace("field=1","field=7"), ready.replace("blocked=00","blocked=01"),
                    ready.replace("-155","2147483647"), ready.replace("-155","-2147483648"),
                    ready+"\nextra", ready.replace("raw=", " raw="), ready.replace("-155","-0"),
                    "power=running gen=2 field=1 blocked=00 err=0 window_ms=0",
                    "power=failed gen=2 field=1 blocked=01 err=3 window_ms=0"):
            run(final=bad)

    @unittest.skipUnless(SHELL, "requires sh")
    def test_usb_input_manual_window_and_generation(self):
        tool = (ROOT / "scripts/nx729j-hardware.sh").read_text(encoding="utf8")
        fixture = r"""
id() { echo "$uid_ans"; }
uname() { echo Darwin; }
stage=before
sleep() {
    [ "$1" = 1 ] || exit 97
    case "$stage" in before) stage=refresh ;; refresh) stage=next ;; sent) stage=running ;; running) stage=done ;; esac
}
sysctl() {
    case "$*" in
        "-w kern.nxusbinput_query=1") echo sent >&2; stage=sent; [ "$busy" = 0 ] ;;
        "-n kern.nxusbinput")
            case "$stage" in
                before) echo "$initial" ;;
                refresh) echo "usb_input=offline gen=1 err=0 window_ms=0" ;;
                next) echo "$next" ;;
                sent) echo "usb_input=pending gen=1 err=0 window_ms=4000" ;;
                running) echo "usb_input=running gen=2 err=0 window_ms=3000" ;;
                done) echo "$final" ;;
            esac ;;
        *) echo unexpected >&2; exit 98 ;;
    esac
}
"""
        command = self.mock_script(fixture, tool)
        ready = "usb_input=ready gen=2 uv=4900000 ua=-225000 age_ms=250 window_ms=2000"
        def run(ok=False, sent=True, **changes):
            values = dict(uid_ans="0", busy="0", initial="usb_input=idle gen=1 err=0 window_ms=0",
                          next="usb_input=idle gen=1 err=0 window_ms=5000", final=ready)
            values.update(changes)
            p = subprocess.run([*command, "input"], text=True,
                               env=dict(os.environ, **values), capture_output=True, timeout=10)
            self.assertEqual(p.returncode == 0, ok, p.stderr)
            self.assertNotIn("unexpected", p.stderr)
            self.assertEqual(p.stderr.splitlines().count("sent"), int(sent))
            self.assertEqual(p.stdout.strip(), ready if ok else "")
        run(ok=True)
        run(sent=False, uid_ans="501")
        run(sent=False, initial="usb_input=offline gen=0 err=0 window_ms=0")
        run(sent=False, next="usb_input=idle gen=2 err=0 window_ms=3000")
        run(sent=False, next="usb_input=idle gen=1 err=0 window_ms=0")
        run(busy="1")
        for bad in (ready.replace("gen=2","gen=1"), ready.replace("age_ms=250","age_ms=4000"),
                    ready.replace("4900000","-1"), ready+"\nextra", "usb_input=running gen=2 err=0 window_ms=0",
                    "usb_input=failed gen=2 err=3 window_ms=0"):
            run(final=bad)

    @unittest.skipUnless(SHELL, "requires sh")
    def test_port_enumeration_is_an_independent_count(self):
        tool = (ROOT / "scripts/nx729j-hardware.sh").read_text(encoding="utf8")
        fixture = """
id() { echo 0; }
uname() { echo Darwin; }
sysctl() {
    case "$2" in
        kern.nxprobe=2) echo sampled >&2 ;;
        kern.nxtypec) echo 'typec st=2 data=unknown' ;;
        kern.nxalt) echo 'alt=offline' ;;
        *) exit 90 ;;
    esac
}
ioreg() {
    [ "$*" = "-p IOService -r -c $5 -d 1 -w 0" ] || exit 91
    [ "$test_mode" != failed ] || return 1
    case "$5" in
        IOService) echo '+-o private <class IOService, id 42>' ;;
        AppleUSBXHCI) echo '+-o private <class AppleUSBXHCIPCI, id 43>' ;;
        IOUSBHostDevice) echo '+-o private <class IOUSBHostDevice, id 44>'
                         echo '+-o private <class IOUSBHostDevice, id 45>' ;;
        IOUSBHostInterface) if [ "$test_mode" = malformed ]; then echo 'private'; fi ;;
        *) return 1 ;;
    esac
}
"""
        command = self.mock_script(fixture, tool)
        for mode, values in (("ok", ("1", "2", "0")), ("failed", ("unknown",) * 3),
                             ("malformed", ("1", "2", "unknown"))):
            with self.subTest(mode=mode):
                p = subprocess.run([*command, "port"],
                                   env=dict(os.environ, test_mode=mode), text=True,
                                   capture_output=True, check=True, timeout=10)
                self.assertEqual(p.stderr.strip(), "sampled")
                self.assertNotIn("private", p.stdout)
                self.assertIn("data=unknown", p.stdout)
                self.assertIn("ioreg xhci=%s usb_devices=%s usb_interfaces=%s" % values, p.stdout)

    @unittest.skipUnless(SHELL, "requires sh")
    def test_login_scale_follows_only_unambiguous_native_menu_entries(self):
        source = (ROOT / "scripts/nx729j-login-scale.sh").read_text(encoding="utf8")
        subprocess.run([SHELL, "-n"], input=source, text=True, check=True)
        job = plistlib.loads(source.split("<<'PLIST'\n", 1)[1].split("\nPLIST", 1)[0].encode())
        self.assertEqual(job["LimitLoadToSessionType"], "Aqua")
        self.assertTrue(job["RunAtLoad"])
        self.assertNotIn("KeepAlive", job)
        self.assertEqual(job["Label"], "local.nx729j.scale")
        guard = source.split("uid=$(id -u)", 1)[0]
        base = "-v nx-touch=2 nx-panel=4 offline-legacy-unit-scale="
        for args, expected in [(base + "1", "1x"), (base + "2 wifi=5", "2x"), ("", ""),
                               (base + "2 nx-panel=3", ""), (base + "2 offline-legacy-unit-scale=1", ""),
                               (base.replace("panel=4", "panel=2") + "2", ""), (base + "20", "")]:
            with self.subTest(args=args):
                result = subprocess.run([SHELL, "-c", guard + 'select_scale "$1"', "test", args],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0 if expected else 1, result.stderr)
                self.assertEqual(result.stdout, expected)

    @unittest.skipUnless(NODE, "node for the mode selection algorithm")
    def test_display_modes(self):
        js = (ROOT / "scripts/nx729j-display.js").read_text(encoding="utf8")
        subprocess.run([NODE, "-e", js + """
const assert = require('node:assert/strict');
const old = [[1760,792,1760,792,120],[880,396,1760,792,120],[1240,558,1240,558,120]];
const choices = [...old,[1240,558,2480,1116,120],[2480,1116,2480,1116,120]];
assert.equal(chooseNative(old,1,120), -1);
assert.equal(chooseNative(old,2,120), -1);
assert.equal(chooseNative(choices,2,120), 3);
assert.equal(chooseNative(choices,1,120), 4);
assert.equal(chooseNative(choices,2,60), -1);
assert.throws(()=>chooseNative([...choices, choices[3]],2,120));
"""], check=True)

    @unittest.skipUnless(SHELL, "requires sh")
    def test_manual_sampling(self):
        tool = (ROOT / "scripts/nx729j-hardware.sh").read_text(encoding="utf8")
        fixture = """
id() { echo 0; }
uname() { echo Darwin; }
sysctl() {
    case "$2" in
        kern.nxprobe=1|kern.nxprobe=2) ;;
        kern.nxprobe=3) echo 'temp requested' >&2 ;;
        kern.nxprobe=4) echo 'fan requested' >&2 ;;
        kern.nxprobe=5) echo 'adsp requested' >&2 ;;
        kern.nxprobe=6) echo 'game requested' >&2 ;;
        kern.nxprobe=7) echo 'pdc requested' >&2 ;;
        kern.nxprobe=8) echo 'charge requested' >&2 ;;
        kern.nxprobe=9) echo 'audio requested' >&2 ;;
        kern.nxprobe=10) echo 'bt requested' >&2 ;;
        kern.nxprobe=11) echo 'accessory requested' >&2 ;;
        kern.nxprobe=12) echo 'dpsw requested' >&2 ;;
        kern.nxprobe=13) echo 'buses requested' >&2 ;;
        kern.nxprobe=14) echo 'adc requested' >&2 ;;
        kern.nxadc) [ "$1" = -n ] || exit 97; echo 'ADC st=2 applied=0' ;;
        kern.nxprobe=15) echo 'soc requested' >&2 ;;
        kern.nxsoc) [ "$1" = -n ] || exit 97; echo 'SOC fmt=19 applied=0' ;;
        kern.nxprobe=16) echo 'bcl requested' >&2 ;;
        kern.nxprobe=17) echo 'supply requested' >&2 ;;
        kern.nxprobe=18) echo 'alarms requested' >&2 ;;
        kern.nxalarms) [ "$1" = -n ] || exit 97; echo 'PMALARM page=10a st=2' ;;
        kern.nxusbsupply) [ "$1" = -n ] || exit 97; echo 'USBSUPPLY st=2 path=usb' ;;
        kern.nxbcl) [ "$1" = -n ] || exit 97; echo 'BCL st=1 applied=0' ;;
        kern.nxpower) [ "$1" = -n ] || exit 97; echo 'power=offline gen=0 field=0 blocked=00 err=0 window_ms=0' ;;
        kern.nxbuses) echo 'BUSES st=stable applied=0' ;;
        kern.nxdpsw) echo 'DPSW st=changed applied=0' ;;
        kern.nxaccessory) echo 'ACCESSORY st=stable applied=0' ;;
        kern.nxbt) echo 'bt: state=done transport=2 files=46 check=0 errno=0 radio=untouched' ;;
        kern.nxaudio) echo 'AUDIO st=stable cfg=000/000/000/000/000 level=na/na/0/na/1 applied=0' ;;
        kern.nxcharge) echo 'SCPQ st=2 phase=taper path=usb' ;;
        kern.nxpdc6) echo 'PDC6 version=30200' ;;
        kern.nxgame) echo 'GAME st=ok pos=up' ;;
        kern.nxadsp) echo 'ADSP rsc=60' ;;
        kern.nxbat_plan) echo 'cmd_db=plan' ;;
        kern.nxbat_bw) echo 'bandwidth=preview' ;;
        kern.nxio_plan) echo 'io=preview' ;;
        kern.nxfan) echo 'FAN st=ok cfg=1c3 level=1 pwm_en=na rpm=na' ;;
        kern.nxusbinput) echo 'usb_input=offline gen=0 err=0 window_ms=0' ;;
        kern.nxsensors) [ "$1" = -n ] || exit 97; echo 'sensors=offline sent=0 err=0 window_ms=0' ;;
        kern.nxsample) [ "$1" = -n ] || exit 97; echo 'sample=offline' ;;
        kern.nxrpc) [ "$1" = -n ] || exit 97; echo 'rpc=uncertain applied=0' ;;
        kern.nxcache) [ "$1" = -n ] || exit 97; echo 'cache=1 gen=0' ;;
        kern.nxtemp) echo 'TSENS st=partial units=dC cpu=401 gpu=na' ;;
        kern.nxinput)
            case "$bad" in
                6) echo 'display off=1 validated=6 copy=5 blank=1 retired=6 transfers=6 err=0' ;;
                7) echo 'display off=0 validated=0 copy=0 blank=0 retired=0 transfers=0 err=0' ;;
                8) echo 'unknown' ;;
                *) echo 'display off=0 validated=6 copy=5 blank=1 retired=6 transfers=6 err=0' ;;
            esac ;;
        kern.nxtypec) echo 'typec st=2' ;;
        kern.nxalt) echo 'alt=unknown' ;;
        kern.nxpanel)
            done_fields="rx=22/4 cmd=a0060052 fired=1"
            if [ "$base" = 0 ]; then done_fields="rx=0/0 cmd=0 fired=0"; fi
            if [ "$bad" -ge 20 ]; then
                seen=$level; goal=na; initial=na; late=na; retries=0
                if [ "$base" = 0 ]; then seen=na; fi
                if [ "$applied" -gt 0 ]; then
                    goal=$level; initial=$level
                    if [ "$bad" -ge 21 ]; then
                        initial=$old; late=$level; retries=1
                        if [ "$bad" != 22 ]; then sent=$((sent+2)); fi
                        if [ "$bad" = 23 ]; then initial=713; fi
                        if [ "$bad" = 24 ]; then late=$old; fi
                        if [ "$bad" = 25 ]; then seen=$old; fi
                    fi
                fi
                done_fields="$done_fields target=$goal observed=$seen first=$initial delayed=$late retries=$retries"
            fi
            case "$bad" in
                10) phase=drain ;;
                11) tpg=30006 ;;
                12) done_fields="rx=22/4 cmd=80370002 fired=0" ;;
                13) done_fields="$done_fields phase=idle" ;;
                14) done_fields="rx=22/4" ;;
                15) sent=11 ;;
            esac
            echo "DSI0 gate=$gate stopped=0 rc=0 base=$base verified=$level packets=$sent writes=$applied $done_fields gcc=1 stat=0 tpg=$tpg ack=0 timeout=0 phase=$phase txn=0" ;;
        kern.nxbright_delta) [ "$bad" != 9 ] || return 1; echo 0 ;;
        kern.nxbright=*|kern.nxbright_delta=*)
            echo "$2" >&2
            old=$level
            if [ "$base" = 0 ]; then
                base=1023; level=$base; sent=5
            else
                sent=$((sent+6)); applied=$((applied+1))
                case "$2" in
                    kern.nxbright_delta=*) delta=${2#*=}; level=$((level+delta)) ;;
                    *=0) level=$base ;;
                    *=-1) level=$((level-32)) ;;
                    *=1) level=$((level+32)) ;;
                esac
            fi
            if [ "$bad" = 2 ]; then sent=$((sent-1)); fi
            if [ "$bad" = 3 ]; then applied=0; fi
            if [ "$bad" = 4 ]; then sent="$sent packets=oops"; fi
            if [ "$bad" = 1 ]; then level=996; fi
            case "$bad" in
                16) gate=busy ;;
                17) gate=display ;;
                18) phase=armed ;;
                19) tpg=30006 ;;
            esac ;;
        *) exit 90 ;;
    esac
}
applied=0; sent=5; phase=idle; tpg=0
if [ "$level" != "$base" ]; then applied=1; sent=11; fi
if [ "$base" = 0 ]; then sent=0; fi
if [ "$bad" = 5 ]; then sent=1; fi
"""
        script = self.mock_script(fixture, tool)
        def check(action, expect, command="", base=1023, level=1023, gate="ready", bad=0, amount=None):
            args = [] if amount is None else [amount]
            node = "kern.nxbright=" if amount is None else "kern.nxbright_delta="
            r = subprocess.run([*script, action, *args],
                               env=dict(os.environ, base=str(base), level=str(level), gate=gate, bad=str(bad)),
                               capture_output=True, text=True, timeout=10)
            self.assertEqual(r.returncode, expect, r.stderr + r.stdout)
            if action in ("port", "cached"):
                self.assertIn("alt=unknown", r.stdout)
            if action in ("temp", "cached"):
                self.assertIn("TSENS st=partial", r.stdout)
            self.assertEqual("temp requested" in r.stderr, action == "temp")
            self.assertEqual("fan requested" in r.stderr, action == "fan")
            self.assertEqual("adsp requested" in r.stderr, action == "adsp")
            self.assertEqual("game requested" in r.stderr, action == "game")
            self.assertEqual("pdc requested" in r.stderr, action == "pdc")
            self.assertEqual("charge requested" in r.stderr, action == "charge")
            self.assertEqual("supply requested" in r.stderr, action == "supply")
            self.assertEqual("alarms requested" in r.stderr, action == "alarms")
            self.assertEqual("PMALARM page=10a" in r.stdout, action in ("alarms", "cached"))
            self.assertEqual("USBSUPPLY st=2" in r.stdout, action in ("supply", "cached"))
            self.assertEqual("audio requested" in r.stderr, action == "audio")
            self.assertEqual("bt requested" in r.stderr, action == "bt")
            self.assertEqual("accessory requested" in r.stderr, action == "accessory")
            self.assertEqual("dpsw requested" in r.stderr, action == "dpsw")
            self.assertEqual("buses requested" in r.stderr, action == "buses")
            self.assertEqual("adc requested" in r.stderr, action == "adc")
            self.assertEqual("soc requested" in r.stderr, action == "soc")
            self.assertEqual("bcl requested" in r.stderr, action == "bcl")
            self.assertEqual("BCL st=1" in r.stdout, action in ("bcl", "cached"))
            self.assertEqual("power=offline" in r.stdout, action == "cached")
            self.assertEqual("SOC fmt=19" in r.stdout, action in ("soc", "cached"))
            self.assertEqual("ADC st=2" in r.stdout, action in ("adc", "cached"))
            self.assertEqual("BUSES st=stable" in r.stdout, action in ("buses", "cached"))
            self.assertEqual("DPSW st=changed" in r.stdout, action in ("dpsw", "cached"))
            self.assertEqual("ACCESSORY st=stable" in r.stdout, action in ("accessory", "cached"))
            self.assertEqual("radio=untouched" in r.stdout, action in ("bt", "cached"))
            self.assertEqual("AUDIO st=stable" in r.stdout, action in ("audio", "cached"))
            self.assertEqual("SCPQ st=2" in r.stdout, action in ("charge", "cached"))
            self.assertEqual("PDC6 version=" in r.stdout, action in ("pdc", "cached"))
            self.assertEqual("GAME st=ok" in r.stdout, action in ("game", "cached"))
            self.assertEqual("ADSP rsc=60" in r.stdout, action in ("adsp", "cached"))
            self.assertEqual("bandwidth=preview" in r.stdout, action == "adsp")
            self.assertEqual("io=preview" in r.stdout, action == "resources")
            self.assertEqual("cmd_db=plan" in r.stdout, action == "adsp")
            self.assertEqual("rpm=na" in r.stdout, action in ("fan", "cached"))
            self.assertEqual("usb_input=offline" in r.stdout, action == "cached")
            self.assertEqual("sensors=offline" in r.stdout, action == "cached")
            self.assertEqual("sample=offline" in r.stdout, action == "cached")
            self.assertEqual("rpc=uncertain" in r.stdout, action == "cached")
            self.assertEqual(r.stdout.count("cache=1 gen=0"), 2 if action == "cached" else 0)
            self.assertEqual([line for line in r.stderr.splitlines() if line.startswith("kern.")],
                             [node + command] if command else [])
        for action in ("resources", "port", "panel", "cached", "temp", "fan", "adsp", "game", "pdc", "charge", "audio", "bt", "accessory", "dpsw", "buses", "adc", "soc", "bcl", "supply", "alarms"):
            check(action, 0)
        for bad in (6, 7, 8, 10, 11, 12, 13, 14, 15):
            check("capture", 1, base=0, level=0, bad=bad)
            for action in ("down", "up", "restore"):
                check(action, 1, bad=bad)
        check("capture", 0, "0", base=0, level=0)
        check("capture", 1, "0", base=0, level=0, bad=2)
        for bad in (16, 17, 18, 19):
            check("capture", 1, "0", base=0, level=0, bad=bad)
            check("down", 1, "-1", bad=bad, amount="1")
        check("capture", 1, base=0, level=0, bad=5)
        check("capture", 1)
        check("restore", 0)
        check("restore", 0, "0", level=991)
        check("up", 0, "1")
        check("down", 0, "-1")
        check("down", 0, "-1", amount="1")
        check("capture", 0, "0", base=0, level=0, bad=20)
        for bad in range(20,26):
            check("down", 0 if bad<=21 else 1, "-1", base=2048, level=2048, bad=bad, amount="1")
        check("up", 0, "8", amount="8")
        check("down", 0, "-32", amount="32")
        check("down", 1, bad=9, amount="2")
        check("up", 1, base=2047, level=2047, amount="1")
        for amount in ("0","33","8+1","08","-1","1.0",""):
            check("up", 2, amount=amount)
        check("restore", 2, amount="2")
        check("down", 1, "-1", bad=1)
        for bad in (2, 3, 4):
            check("down", 1, "-1", bad=bad)
        check("down", 1, bad=5)
        check("down", 1, gate="busy")
        check("down", 1, base=64, level=64)
        check("up", 1, base=2047, level=2047)
        check("up", 1, base=0, level=0)
        check("up", 1, level=1151)
