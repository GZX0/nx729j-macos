"""Test bounded PDR client with fixed synthetic sysctl records."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or shutil.which("sh", path="C:/Program Files/Git/bin")
STUB = """
id() { echo "$uid"; }
uname() { echo Darwin; }
sleep() { [ "$1" = 1 ] || exit 81; }
exec 3<records
sysctl() {
    case "$*" in
        "-n kern.nxdomains") IFS= read -r record <&3 || { echo exhausted >&2; exit 80; }
            echo "$record" ;;
        "-w kern.nxdomains_query="[12]) echo "$2" >&2; [ "$uid" = 0 ] ;;
        *) echo unexpected >&2; exit 79 ;;
    esac
}
"""


def line(sensor="idle", audio="idle", error="0/0", closed="0/0", window=0):
    return f"pdr=1 sensor={sensor} audio={audio} error={error} closed={closed} window_ms={window}"


@unittest.skipUnless(SH, "requires sh")
class Domains(unittest.TestCase):
    def simulate(self, arg, records, ok=False, issued=0, uid=0):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as td:
            src = (ROOT / "scripts/nx729j-domains.sh").read_text(encoding="utf8")
            (Path(td) / "run.sh").write_bytes((STUB+src).encode())
            (Path(td) / "records").write_bytes(("\n".join(records)+"\n").encode())
            p = subprocess.run([SH, "run.sh", arg], cwd=td, text=True, env=dict(os.environ, uid=str(uid)),
                               timeout=15, capture_output=True)
            self.assertEqual(p.returncode == 0, ok, p.stderr+p.stdout)
            self.assertNotRegex(p.stderr+p.stdout, "unexpected|exhausted|private")
            self.assertEqual([x for x in p.stderr.splitlines() if x.startswith("kern.")],
                             [f"kern.nxdomains_query={issued}"] if issued else [])
            self.assertEqual(p.stdout.splitlines(), [records[-1]] if ok else [])

    def test_observe(self):
        self.simulate("sensor", [line(), line(window=2000), line("pending"), line("waiting"),
                                 line("down", closed="1/0")], True, 1)
        self.simulate("audio", [line("down", closed="1/0", window=5000),
                                line("down", "up", closed="1/1")], True, 2)
        self.simulate("status", [line()], True, uid=501)
        self.simulate("sensor", [line("up", closed="1/0")], True)

    def test_reject(self):
        self.simulate("both", [])
        self.simulate("sensor", [], uid=501)
        for row in (line("up"), line("waiting"), line("failed", error="4/0"), line("expired"),
                    line(window=5001), line("private"), line()+" extra"):
            self.simulate("sensor", [row])

    def test_never_resubmit(self):
        self.simulate("audio", [line()]*17)
        for last in (line(), line(audio="failed", error="0/4"), line(audio="down")):
            self.simulate("audio", [line(window=5000), last], issued=2)
