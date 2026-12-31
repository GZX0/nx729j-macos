"""Exercise both battery boot scripts against a file-backed fake phone only."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile
import unittest


SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
SHELL = shutil.which("sh", path="C:/Program Files/Git/bin") or shutil.which("sh")
LABEL = "org.unixnu.nx729j.battery"
HELPER = "/Library/PrivilegedHelperTools/" + LABEL
BOOT = "nx729j-battery-boot.sh"
ADSP = "nx729j-adsp-online.sh"
PROFILE = ("-nxr nx-panel=4 adsp=2 nx-co=1 battery=2 usb=0 audio=0 gpu-metal=1 "
           "fb-gpu=0 nx-bl=1 wifi=5 nx-touch=2 data-persist=2")
CHARGING = "phase=6 percent=86 usb=1 details=1 status=1 uv=8694000 ua=1123000 decic=331"
DISCHARGING = "phase=6 percent=79 usb=0 details=1 status=2 uv=8073000 ua=-661000 decic=314"
WRITES = [
    "kern.nxipcc_claim=1", "kern.nxpdc_parent=1",
    "kern.nxprobe=7", "kern.nxpdc_pin=1",
    "kern.nxprobe=7", "kern.nxpdc_spi=1",
    "kern.nxprobe=7", "kern.nxpdc_enable=1",
    "kern.nxprobe=7", "kern.nxadsp_start=2",
    "kern.nxglink_start=1", "kern.nxbat_publish=1",
]

# Keep the relative working directory across processes. No real sysctl, device
# utility, sync or wall-clock delay is allowed, including in the child shell.
MOCK = r"""
id() { echo "$MOCK_UID"; }
uname() { echo Darwin; }
sync() { [ -d in-flight ] && echo sync >>trace; }
sleep() {
    echo "wait $1" >>trace
    case "$1" in
        10) if [ -e waited ]; then echo stalled >>trace; exit 91; fi
            : >waited
            if [ "$WAIT" = disable ]; then : >disabled; fi ;;
        1) read -r s <state
           case "$s" in
               2222220030) echo 2222231030 >state ;;
               2222232030) echo "2222233${UCSI}31" >state ;;
               2222233[01]32) echo "2222233${UCSI}33" >state ;;
           esac ;;
    esac
}
fake_ifconfig() {
    [ "$1" = en0 ] || return 1
    echo wifi >>trace
    echo 'en0: flags=8863<UP,BROADCAST,SMART,RUNNING,SIMPLEX,MULTICAST> mtu 1500'
    if [ "$WAIT" = ip ] && [ ! -e waited ]; then echo '    inet 169.254.1.2'
    else echo '    inet 192.0.2.4'; fi
    echo '    status: active'
}
fake_ioreg() {
    read -r s <state
    case "$s:$EXTRA" in
        2222233?33:*|*:early|2222233?31:late) echo '+-o battery  <class NxPowerSource, id 1>' ;;
    esac
}
fake_pmset() { [ "$PMSET" = yes ] && echo '  -InternalBattery-0 79%; discharging;'; }
fake_pdc() {
    case "$1" in
        2200000040) typ=4; bit=0; ones=3; tail= ;;
        2220000040) typ=6; bit=0; ones=3; tail=' spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none' ;;
        2222000040) typ=6; bit=0; ones=2; tail=' spi486=edge layout=1 bank_idle=1 guard=1 missing=0 block=none' ;;
        2222210040) typ=6; bit=1; ones=2; tail=' spi486=edge layout=1 bank_idle=0 guard=1 missing=0 block=none' ;;
        *) return 1 ;;
    esac
    echo "PDC6 masked=1 type_bits=$typ enable_bit=$bit wdog=71 spis=47 gpios=96 direct=1 spi_ones=$ones/7 smem=0 change=0 slave=absent veto=0${tail} applied=0"
}
fake_sysctl() {
    read -r s <state
    if [ "$1" = -w ]; then
        [ -d in-flight ] || { echo unguarded >>trace; return 1; }
        echo "$2" >>trace
        [ "$2" != "$FAIL" ] || return 1
        case "$s:$2" in
            0000000010:kern.nxipcc_claim=1) echo 2000000010 >state ;;
            2000000010:kern.nxpdc_parent=1) echo 2200000040 >state ;;
            22*:kern.nxprobe=7) : ;;
            2200000040:kern.nxpdc_pin=1) echo 2220000040 >state ;;
            2220000040:kern.nxpdc_spi=1) echo 2222000040 >state ;;
            2222000040:kern.nxpdc_enable=1) echo 2222210040 >state ;;
            2222210040:kern.nxadsp_start=2) echo 2222220030 >state ;;
            2222231030:kern.nxglink_start=1) echo 2222232030 >state ;;
            2222233[01]31:kern.nxbat_publish=1) echo "2222233${UCSI}32" >state ;;
            *) echo unexpected >>trace; return 1 ;;
        esac
        return 0
    fi
    case "$*" in
        '-n kern.uuid kern.version') printf '%s\n' fake-id fake-version ;;
        '-n kern.bootargs') echo "$PROFILE" ;;
        '-n kern.nxhost') echo 'host=idle gen=0' ;;
        '-n kern.nxpan_rx') echo 'pan_rx=1 port0=0' ;;
        '-n kern.nxucsi_events') echo 'events gen=0 basic=0' ;;
        '-n kern.nxrot') echo 'nxrot v=1 service=1' ;;
        '-n kern.nxipcc_claim kern.nxpdc_parent kern.nxpdc_pin kern.nxpdc_spi kern.nxpdc_enable kern.nxadsp_start kern.nxglink_start kern.nxucsi_start kern.nxbat_start kern.nxbat_publish')
            printf '%s\n' "$s" | fold -w1 ;;
        '-n kern.unixnu_wifi_diag')
            echo 'wifi: st=17 ep=110717cb mhi=21 nw_st=4 scans=14 frames=4753 err=0 lines=1392' ;;
        '-n kern.nxwcn_ready')
            echo wcn >>trace
            if [ -e waited ]; then echo 1; else echo 0; fi ;;
        '-n kern.nxpdc6') fake_pdc "$s" ;;
        '-n kern.nxload')
            case "$s" in
                222223*) echo 'load v=2 mode=2 receipt=0 phase=5 why=0 line=261 flags=63 gate=pass post=63 delta=0' ;;
                *) echo 'load v=2 mode=0 receipt=none' ;;
            esac ;;
        '-n kern.rm8')
            if [ "$s" = 2222231030 ]; then st=11; else st=13; fi
            echo "adsp st=$st err=0 slave=6 items=30c aoss=1704 rsc=30000 tcs=1"
            echo 'fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4' ;;
        '-n kern.nxbat') echo "$SAMPLE" ;;
        *) echo unexpected >>trace; return 1 ;;
    esac
}
"""


def instrument(name):
    text = (SCRIPTS / name).read_text(encoding="utf8")
    for binary, mock in (("/usr/sbin/sysctl", "fake_sysctl"), ("/usr/sbin/ioreg", "fake_ioreg"),
                         ("/usr/bin/pmset", "fake_pmset"), ("/sbin/ifconfig", "fake_ifconfig")):
        text = text.replace(binary, mock)
    text = text.replace("cd " + HELPER, "cd .")
    if HELPER in text or " /Library/" in text:
        raise AssertionError("unexpected helper path")
    return MOCK + text


@unittest.skipUnless(SHELL, "requires POSIX sh")
class BatteryBoot(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for name in (BOOT, ADSP):
            (self.root / name).write_text(instrument(name), encoding="utf8", newline="\n")
        self.kernel = self.root / "kernel.id"
        self.kernel.write_bytes(b"fake-id\nfake-version\n")
        self.marker = self.root / "in-flight"

    def boot(self, state="0000000010", *, rc=0, **changes):
        (self.root / "state").write_bytes((state + "\n").encode("ascii"))
        trace = self.root / "trace"
        trace.write_bytes(b"")
        (self.root / "waited").unlink(missing_ok=True)
        env = dict(os.environ, MOCK_UID="0", PROFILE=PROFILE, WAIT="", EXTRA="", PMSET="yes",
                   SAMPLE=CHARGING, UCSI="1", FAIL="")
        env.update(changes)
        p = subprocess.run([SHELL, BOOT], cwd=self.root, env=env, capture_output=True,
                           text=True, timeout=30, check=False)
        self.trace = trace.read_text().splitlines()
        self.assertEqual(p.returncode, rc, (self.trace, p.stdout, p.stderr))
        for bad in ("unexpected", "unguarded", "stalled"):
            self.assertNotIn(bad, self.trace)
        self.writes = [x for x in self.trace if x.startswith("kern.")]
        status = self.root / "status"
        return status.read_text().strip() if status.exists() else None

    def test_launch_once(self):
        with (SCRIPTS / (LABEL + ".plist")).open("rb") as f:
            job = plistlib.load(f)
        self.assertEqual(job["Label"], LABEL)
        self.assertEqual(job["ProgramArguments"], ["/bin/sh", HELPER + "/" + BOOT])
        self.assertEqual(job["UserName"], "root")
        self.assertIs(job["RunAtLoad"], True)
        self.assertIs(job["KeepAlive"], False)
        self.assertNotIn("StartInterval", job)

    def test_cold_boot_wait_reload_then_boot_unplugged(self):
        self.assertEqual(self.boot(WAIT="ip"), "live")
        self.assertEqual(self.trace[:6], ["wifi", "wait 10", "wifi", "wait 3", "wifi", "sync"])
        self.assertEqual(self.writes, WRITES)
        self.assertFalse(self.marker.exists())
        self.assertEqual(self.boot("2222233133"), "already-live")
        self.assertEqual(self.trace, [])
        (self.root / "require-wcn-ready").touch()
        self.assertEqual(self.boot(UCSI="0", SAMPLE=DISCHARGING), "live")
        self.assertEqual(self.trace[:8], ["wifi", "wcn", "wait 10", "wifi", "wcn", "wait 3", "wifi", "wcn"])
        self.assertEqual(self.writes, WRITES)
        self.assertFalse(self.marker.exists())

    def test_already_live_and_inconsistent_source(self):
        for ucsi in "034":
            self.assertEqual(self.boot("2222233" + ucsi + "33"), "already-live")
            self.assertEqual(self.trace, [])
        self.assertEqual(self.boot("2222233133", PMSET="no", rc=1), "stopped-inconsistent")
        self.assertEqual(self.writes, [])
        self.assertEqual(self.boot(EXTRA="early", rc=1), "stopped-duplicate")
        self.assertEqual(self.writes, [])
        self.assertFalse(self.marker.exists())

    def test_wait_can_be_disabled(self):
        (self.root / "require-wcn-ready").touch()
        self.assertEqual(self.boot(WAIT="disable"), "waiting-wifi")
        self.assertEqual(self.trace, ["wifi", "wcn", "wait 10"])
        self.assertEqual(self.boot(), "waiting-wifi")
        self.assertEqual(self.trace, [])
        self.assertFalse(self.marker.exists())

    def test_profile_and_partial_start(self):
        self.assertEqual(self.boot("2222210040", rc=1), "stopped-nonempty")
        self.assertEqual(self.trace, [])
        for suffix in (" usb=1", " nx-acm=1", " adsp=2"):
            self.assertEqual(self.boot(PROFILE=PROFILE + suffix, rc=1), "stopped-profile")
            self.assertEqual(self.trace, [])
        self.kernel.write_bytes(b"other-image\n")
        self.assertEqual(self.boot(rc=1), "stopped-profile")
        self.assertEqual(self.trace, [])

    def test_failed_adsp_blocks_retry_across_reboot(self):
        self.assertEqual(self.boot(FAIL="kern.nxadsp_start=2", rc=1), "stopped-adsp")
        self.assertEqual(self.writes, WRITES[:-2])
        self.assertTrue(self.marker.is_dir())
        self.assertEqual(self.boot(), "stopped-adsp")
        self.assertEqual(self.trace, [])
        self.assertTrue(self.marker.is_dir())

    def test_concurrent_source_prevents_publish(self):
        self.assertEqual(self.boot(EXTRA="late", rc=1), "stopped-duplicate")
        self.assertEqual(self.writes, WRITES[:-1])
        self.assertTrue(self.marker.is_dir())

    def test_publish_failure_not_retried(self):
        self.assertEqual(self.boot(FAIL="kern.nxbat_publish=1", rc=1), "stopped-publish")
        self.assertEqual(self.writes, WRITES)
        self.assertTrue(self.marker.is_dir())
        self.assertEqual(self.boot(), "stopped-publish")
        self.assertEqual(self.trace, [])
