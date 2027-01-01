"""Run the production one-shot guard against a mock of the Darwin sysctls."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
GIT_SH = Path("C:/Program Files/Git/bin/sh.exe")
SH = shutil.which("sh") or (str(GIT_SH) if GIT_SH.is_file() else None)
SOURCE = (ROOT / "scripts/nx729j-thermal-guard.sh").read_text(encoding="ascii")
MOCK = r"""
platform() { echo "$SYSTEM"; }
userid() { echo "$UID_MOCK"; }
stage=before
sysctl_mock() {
    printf '%s\n' "$*" >&2
    case "$*" in
        '-n kern.nxcache')
            if [ "$stage" = before ]; then echo "$BEFORE"; else echo "$AFTER"; fi ;;
        '-w kern.nxprobe=3')
            if [ "$FAIL" = yes ]; then return 9; fi
            stage=after ;;
        '-n kern.nxtemp') echo "$SAMPLE" ;;
        *) exit 66 ;;
    esac
}
"""
SCRIPT = MOCK + SOURCE.replace("/usr/bin/uname", "platform").replace("/usr/bin/id", "userid").replace(
    "/usr/sbin/sysctl", "sysctl_mock")
CALLS = ["-n kern.nxcache", "-w kern.nxprobe=3", "-n kern.nxtemp", "-n kern.nxcache"]


def cache(gen, age="na"):
    ages = ["na", "7535", str(age)] + ["na"] * 15
    return f"cache=1 gen={gen} age_ms=" + "/".join(ages)


def sample(*, temp=400, slot=(0, 0), default=400, alarm="0/0/0"):
    zones = [[default] * n for n in (16, 16, 9)]
    zones[slot[0]][slot[1]] = temp
    a, b, c = zones
    d0, d1, d2 = max(b[1:4]), max(a[5:13]), max(a[13:])
    trips = (480, 580, 680, 780, 850)
    curve = "/".join(str(sum(b[1] >= t - h for t in trips)) for h in (0, 30))
    return (f"TSENS st=ok units=dC cpu={max(d0, d1, d2)} gpu={max(c[1:])} "
            f"cpu0_2={d0} cpu3_6={d1} cpu7={d2} ddr={b[9]} mapped=7 ready=7 "
            f"valid=ffff/ffff/1ff enabled=ffff/ffff/1ff alarm={alarm} "
            f"v=20080000/20080000/20080000 cpu0={b[1]} fan_curve={curve} applied=0 zones="
            + "/".join(",".join(map(str, row)) for row in zones))


@unittest.skipUnless(SH, "requires POSIX sh and awk")
class ThermalGuard(unittest.TestCase):
    def guard(self, result, calls=CALLS, args=(), **changes):
        env = dict(os.environ, SYSTEM="Darwin", UID_MOCK="0", FAIL="no",
                   BEFORE=cache(14), SAMPLE=sample(), AFTER=cache(15, 12))
        env.update(changes)
        p = subprocess.run([SH, "-s", "--", *args], input=SCRIPT.encode("ascii"),
                           capture_output=True, timeout=10, env=env)
        out, err = p.stdout.decode(), p.stderr.decode()
        self.assertEqual(p.returncode, result, (out, err))
        self.assertEqual([line for line in err.splitlines() if line.startswith("-")], calls)
        self.assertNotIn("zones=", (out + err).replace("zones=41 ", ""))
        if result:
            self.assertNotIn("thermal=pass", out)
        return out

    def test_no_implicit_actions(self):
        self.guard(2, [], args=["start"])
        self.guard(1, [], SYSTEM="Linux")
        self.guard(1, [], UID_MOCK="501")
        self.guard(1, CALLS[:2], FAIL="yes")

    def test_complete_and_cold(self):
        self.assertIn("thermal=pass reason=ok age_ms=12 zones=41", self.guard(0))
        cold = self.guard(0, SAMPLE=sample(temp=-400, default=-400), AFTER=cache(15, 1000))
        self.assertIn("cpu=-40.0C gpu=-40.0C hottest=-40.0C", cold)
        for t, band in [(449, "0/0"), (450, "0/1"), (480, "1/1"), (820, "4/5"), (849, "4/5")]:
            self.assertIn("fan_curve=" + band, self.guard(0, SAMPLE=sample(temp=t, slot=(1, 1))))

    def test_alarm_or_hot_even_outside_cpu_and_gpu(self):
        for alarm in ("8000/0/0", "0/80/0", "0/0/100", "ffff/ffff/1ff"):
            self.assertIn("reason=alarm", self.guard(3, SAMPLE=sample(alarm=alarm)))
        for slot in ((0, 0), (0, 6), (0, 15), (1, 1), (1, 4), (1, 9), (1, 15), (2, 0), (2, 8)):
            out = self.guard(3, SAMPLE=sample(temp=850, slot=slot))
            self.assertIn(f"hottest=85.0C tsens={slot[0]}.{slot[1]}", out)
        self.assertIn("reason=temperature", self.guard(3, SAMPLE=sample(temp=1500)))

    def test_generation_and_age(self):
        for bad in (cache(14, 1), cache(16, 1), cache("015", 2), cache(15, 1001),
                    cache(15), cache(15, "-1"), cache(15, "1e2"), cache(15, "12/3"),
                    cache(15, 1) + "/na",
                    cache(15, 2).replace("/na", "/1"), cache(15, 1) + "\nother"):
            self.guard(1, AFTER=bad)
        self.guard(1, BEFORE=cache(9007199254740992), AFTER=cache(9007199254740993, 1))

    def test_invalid_sensor_data_and_inconsistent_summaries(self):
        raw = sample()
        for old, new in (("st=ok", "st=partial"), ("units=dC", "units=C"), ("ready=7", "ready=6"),
                         ("valid=ffff", "valid=7fff"), ("enabled=ffff", "enabled=0000"),
                         ("alarm=0", "alarm=00"), ("0/0/0", "0/0/200"),
                         ("v=2008", "v=1008"), ("cpu0=400", "cpu0=401"), ("0/0 applied", "0/1 applied"),
                         ("applied=0", "applied=1"), ("400,", "na,"), ("400,", "0400,"),
                         ("400,", "-0,"), ("400,", "400,400,"), ("TSENS ", "TSENS  "),
                         ("TSENS ", "TSENS\t"), ("TSENS ", "TSENS\n"), ("400,", "401,")):
            with self.subTest(new=new):
                self.guard(1, SAMPLE=raw.replace(old, new))
        for bad in (raw[:-4], raw + ",", raw + " secret", sample(temp=1501), sample(temp=-401)):
            self.guard(1, SAMPLE=bad)
