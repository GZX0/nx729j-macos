"""Simulate a single local or SSH session with Darwin sysctl stubs."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHELL = shutil.which("sh") or shutil.which("sh", path="C:/Program Files/Git/bin")
META = ("sensors=ready sent=12 err=0 window_ms=0 done=3f present=3f available=3f physical=3f primary=3f"
        " stream=3c change=03 hlos_bad=00 dri_known=03 dri=02 eligible=3f"
        " models=stk3,stk3,lsm6,lsm6,ak09,lps2 age_ms=100 round=2")
IDLE = "sample=idle kind=0 tried=00 options=3f window_ms=5000 round=2 err=0 stopped=0 closed=0 uncertain=0"
START = "sensors=idle sent=0 err=0 window_ms=5000"
NAMES = "light proximity accel gyro mag pressure".split()
VALUES = ("150000,0,0", "1,0,0", "-9800,0,0", "-2,4,5", "35120,40200,11000", "1013000,0,0")


def result(i):
    tried = (1 << i)-1
    return (f"sample=ready kind={i} tried={tried:02x} options={63-tried:02x} window_ms={4000 if i<6 else 0}"
            f" round=2 err=0 stopped=1 closed=1 uncertain=0 count=3 accuracy=3 data={VALUES[i-1]}"
            f" axis={'-x' if i==3 else 'na'} age_ms=40")


STUB = """
id() { echo "$fake_user"; }
uname() { echo Darwin; }
sleep() { [ "$1" = 1 ] || exit 79; }
exec 3<responses
sysctl() {
    case "$*" in
        "-w kern.nxsensors_query=1"|"-w kern.nxsample_query="*)
            echo "$2" >&2; [ "$reject" != "$2" ] ;;
        "-n kern.nxsample"|"-n kern.nxsensors")
            IFS= read -r row <&3 || { echo exhausted >&2; exit 80; }
            printf '%s\\n' "$row" ;;
        *) echo unexpected >&2; exit 81 ;;
    esac
}
"""


@unittest.skipUnless(SHELL, "requires sh")
class ManualSensors(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None)
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        source = (ROOT / "scripts/nx729j-sensors.sh").read_text(encoding="utf-8")
        (self.dir / "sensor.sh").write_bytes((STUB + source).encode())

    def simulate(self, args, rows, issued=(), ok=False, user="0", reject=""):
        (self.dir / "responses").write_bytes(("\n".join(rows)+"\n").encode())
        p = subprocess.run([SHELL, "sensor.sh", *args], cwd=self.dir, text=True,
                           env=dict(os.environ, fake_user=user, reject=reject),
                           capture_output=True, timeout=25)
        self.assertEqual(p.returncode == 0, ok, p.stderr+p.stdout)
        self.assertNotIn("unexpected", p.stderr)
        self.assertNotIn("exhausted", p.stderr)
        self.assertNotIn("private", p.stderr+p.stdout)
        if rows and rows[0] == "sensors=offline sent=0 err=0 window_ms=0":
            self.assertIn("SSC client offline", p.stderr)
            self.assertIn("QRTR service 400", p.stderr)
        self.assertEqual([l for l in p.stderr.splitlines() if l.startswith("kern.")],
                         ["kern.nxsensors_query=1" if n==0 else f"kern.nxsample_query={n}" for n in issued], p.stderr)
        return p.stdout.splitlines()

    def test_one_explicit_session(self):
        rows = [START.replace("5000", "0"), START, "sensors=pending sent=0 err=0 window_ms=0",
                "sensors=domain sent=0 err=0 window_ms=0", "sensors=registry sent=0 err=0 window_ms=0",
                "sensors=running sent=4 err=0 window_ms=0", META,
                IDLE.replace("5000","0"), IDLE]
        for phase in ("pending", "arming", "collecting", "stopping", "closing"):
            active = int(phase!="pending")
            rows.append(f"sample={phase} kind=1 tried=0{active} options=00 window_ms=0 round=2"
                        f" err=0 stopped=0 closed=0 uncertain={active}")
        want = [META]
        issued = [0]
        for i, name in enumerate(NAMES, 1):
            rows.append(result(i))
            if i<6:
                rows.append(result(i))
            want.append(name+" "+result(i))
            issued.append(2*512+((1 << (i-1))-1)*8+i)
        self.assertEqual(self.simulate(["read", *NAMES], rows, issued, True), want)

    def test_discovery_and_repeat(self):
        self.assertEqual(self.simulate(["discover"], [META], ok=True), [META])
        renew = "sensors=renew sent=7 err=0 window_ms=5000"
        self.simulate(["discover"], [renew, META], [0], True)
        missing = "sensors=missing sent=0 err=0 window_ms=0"
        self.simulate(["read","light"], [START, missing], [0])
        self.simulate(["discover"], [missing, missing.replace("ms=0", "ms=4000"), META], [0], True)
        self.simulate(["read","proximity"], [META, result(1), result(2)], [1034], True)
        self.simulate(["read","light"], [META, result(1)])
        self.simulate(["read","light"], [META, IDLE], [1025], reject="kern.nxsample_query=1025")
        self.simulate(["discover"], [START], [0], reject="kern.nxsensors_query=1")
        self.simulate(["discover"], ["sensors=idle sent=0 err=0 window_ms=0"]*13)
        for args in ([], ["read"], ["discover","light"], ["read","mag","mag"], ["read","wifi"]):
            self.simulate(args, [])
        self.simulate(["read","light"], [META], user="501")

    def test_unavailable_or_invalid_metadata(self):
        for row in (META.replace(" round=2",""), META+" private", META.replace("dri=02","dri=03"),
                    META.replace("3f available","3e available"), META.replace("round=2","round=0"),
                    META.replace("lsm6,lsm6","icm4,lsm6"), META.replace("eligible=3f","eligible=3e"),
                    META.replace("age_ms=100","age_ms=26500"), "sensors=offline sent=0 err=0 window_ms=0"):
            with self.subTest(row=row):
                self.assertEqual(self.simulate(["read","light"], [row]), [row] if "3e models" in row or
                                 "age_ms=26500" in row else [])

    def test_stop_on_ambiguous_trial(self):
        row=result(1)
        for bad in (row.replace("closed=1","closed=0"), row.replace("uncertain=0","uncertain=1"),
                    row.replace("stopped=1","stopped=0"), row.replace("round=2","round=3"),
                    row.replace("kind=1","kind=2"), row.replace("tried=01","tried=03"),
                    row.replace("150000","250000001"), row+" private",
                    "sample=failed kind=1 tried=01 options=00 window_ms=0 round=2 err=8 stopped=0 closed=1 uncertain=1"):
            self.assertEqual(self.simulate(["read","light","gyro"], [META, IDLE, bad], [1025]), [META])
        for bad in (row.replace("round=2","round=3"),result(2),row.replace("stopped=1","stopped=0")):
            self.assertEqual(self.simulate(["read","light","gyro"], [META, IDLE, row, bad], [1025]),
                             [META, "light "+row])
