"""Exercise the cached BSS reader and timing calculation without any network."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ABI = ROOT / "drivers/Ath12kWifi/include"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class Timing(unittest.TestCase):
    @unittest.skipUnless(CXX and (ABI / "nw_abi.h").exists(), "requires C++17 and Ath12kWifi")
    def test_associated_cache(self):
        source = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")
        start = source.index("static unsigned nxDtimPeriod(")
        body = source[start:source.index("#endif", start)]
        code = """
#include <assert.h>
#include <string.h>
#include "nw_abi.h"
static nw_wifi_status station;
static nw_bss_info cache[2];
static bool roamed, fail;
static int reads, logs, count = 2;
static unsigned period;
void nw_wifi_status_get(nw_wifi_status *out) {
    *out = station;
    if (roamed && reads) out->bssid[0] = 4;
}
int nw_wifi_bss_count() { return count; }
int nw_wifi_bss_get(int i, nw_bss_info *out) {
    assert(i >= 0 && i < 2);
    ++reads;
    *out = cache[i];
    return fail ? -1 : 0;
}
static void native_wifi_logf(int level, const char *fmt, unsigned tu, unsigned dtim) {
    assert(level == 6 && !strcmp(fmt, "wifi: cached beacon-tu %u dtim %u"));
    assert(tu == 100 && dtim == period);
    ++logs;
}
""" + body + """
int main() {
    station.state = NW_STA_UP;
    station.freq_mhz = cache[1].freq_mhz = 2412;
    cache[1].beacon_int = 100;
    nxLogBeacon();
    assert(!reads && !logs);
    station.bssid[0] = cache[1].bssid[0] = 2;
    const uint8_t ies[] = {0, 0, 5, 4, 1, 3, 0, 0};
    memcpy(cache[1].ie, ies, sizeof ies);
    for (unsigned n = 0; n < sizeof ies; ++n) {
        cache[1].ie_len = n;
        assert(!nxDtimPeriod(cache[1]));
    }
    cache[1].ie_len = sizeof ies;
    period = 3;
    nxLogBeacon();
    assert(reads == 2 && logs == 1);
    period = 0;
    cache[1].ie[4] = 3; // DTIM count must be below period.
    nxLogBeacon();
    cache[1].ie[4] = 1;
    memcpy(cache[1].ie + sizeof ies, ies, sizeof ies);
    cache[1].ie_len = 2 * sizeof ies;
    nxLogBeacon();
    cache[1].ie_len = 385;
    nxLogBeacon();
    assert(logs == 4);
    cache[0] = cache[1]; // no ambiguous matches
    nxLogBeacon();
    cache[0].freq_mhz = 5180;
    reads = 0;
    roamed = true;
    nxLogBeacon();
    assert(reads == 2);
    roamed = false;
    fail = true;
    nxLogBeacon();
    fail = false;
    count = 129;
    nxLogBeacon();
    count = 1; // only the wrong frequency
    nxLogBeacon();
    assert(logs == 4);
}
"""
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            src = Path(tmp) / "timing.cpp"
            src.write_text(code, encoding="utf-8")
            exe = src.with_suffix(".exe" if os.name == "nt" else "")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", ABI, src, "-o", exe],
                           cwd=tmp, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            subprocess.run([exe], cwd=tmp, check=True, timeout=10)

    @unittest.skipUnless(shutil.which("pwsh"), "requires PowerShell")
    def test_timing_offline(self):
        script = (ROOT / "scripts/nx729j-hotspot.ps1").read_text(encoding="utf-8")
        body = script[script.index("function Measure-Nx729jPhase"):script.index("$ErrorActionPreference")]
        check = """
$ErrorActionPreference = "Stop"
$rows = @(0..3 | ForEach-Object {
    [pscustomobject]@{State='Success'; StartMs=25*$_; RttMs=100-25*$_}
})
if ($null -ne (Measure-Nx729jPhase $rows[0..2] 100)) { throw "short sample" }
$rows += [pscustomobject]@{State='TimedOut'; StartMs=72; RttMs=$null}
$result = Measure-Nx729jPhase $rows 100
if ($result.Pairs -ne 4 -or $result.SendConcentration -ne 0 -or $result.ReplyConcentration -ne 1) {
    throw "invalid result"
}
"""
        subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", body + check], check=True, timeout=15)
