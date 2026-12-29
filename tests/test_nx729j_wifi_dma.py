"""Exercise NX729J WCN7850 table layout and the optional pinned UFS patch."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
UFS = Path(os.environ.get("NX729J_UFS_SOURCE", ROOT / "drivers/ShengUfs"))


@unittest.skipUnless(CXX, "requires C++17")
class WifiDma(unittest.TestCase):
    def run_model(self, folder, source):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        exe = folder / ("dma.exe" if os.name == "nt" else "dma")
        env = dict(os.environ, TMP=str(folder), TEMP=str(folder))
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-nostdinc++",
                 "-fno-exceptions", "-fno-rtti", "-I", ROOT / "package"]
        subprocess.run([*compiler, *flags, source, "-o", exe], cwd=folder, env=env, check=True)
        subprocess.run([exe], check=True, cwd=folder, timeout=15)

    def test_tables(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            self.run_model(Path(tmp), ROOT / "tests/nx729j_wifi_dma.cpp")

    def test_sensor_routes(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            self.run_model(Path(tmp), ROOT / "tests/nx729j_sensor_routes.cpp")

    def test_routes(self):
        for part in ("select", "stream"):
            with self.subTest(part=part), tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
                self.run_model(Path(tmp), ROOT / f"tests/nx729j_wifi_{part}.cpp")

    def test_early_attach(self):
        # Execute the real allocation, guard and publication code. Replace
        # only the two AArch64 operations in this host-only translation unit.
        source = (ROOT / "package/NxWifiAttach.inc").read_text(encoding="utf-8")
        source = source.replace('__asm__ volatile ("dsb sy" ::: "memory");', 'barrier();')
        source = source.replace('__asm__ volatile ("dc cvac, %0" :: "r"(table.va + off) : "memory");',
                                'cache_line(table.va + off);')
        self.assertNotIn("__asm__", source)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            path = Path(tmp) / "attach.cpp"
            model = (ROOT / "tests/nx729j_wifi_attach.cpp").read_text(encoding="utf-8")
            path.write_text(model.replace('#include "NxWifiAttach.inc"', source), encoding="utf-8")
            self.run_model(Path(tmp), path)

    def test_apple80211_single_dispatch(self):
        source = (ROOT / "package/ShengEthernet.cpp").read_text(encoding="utf-8")
        start = source.index("static errno_t airportFilterIoctl(")
        end = source.index("static void airportFilterEvent(", start)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            path = Path(tmp) / "filter.cpp"
            path.write_text("""
#include <assert.h>
#include <errno.h>
using ifnet_t = void *;
using protocol_family_t = unsigned;
using errno_t = int;
constexpr unsigned long SHENG_SIOCGA80211 = 1, SHENG_SIOCSA80211 = 2;
constexpr int EJUSTRETURN = -2;
static int calls, status;
static int handler(unsigned long, void *) { ++calls; return status; }
static int (*gWifiRequest)(unsigned long, void *) = handler;
static int (*gAwdlRequest)(unsigned long, void *);
struct ShengWifiInterface {
    bool isAwdl = false;
""" + source[start:end] + """
};
int main() {
    ShengWifiInterface iface;
    int arg = 0;
    auto dispatch = [&](unsigned long cmd) {
        int result = iface.airportFilterIoctl(&iface, nullptr, 0, cmd, &arg);
        if (result == EJUSTRETURN) return 0;
        if (!result) return handler(cmd, &arg); // dlil.c would invoke if_ioctl
        return result;
    };
    assert(dispatch(1) == 0 && calls == 1);
    assert(dispatch(2) == 0 && calls == 2);
    assert(dispatch(3) == EOPNOTSUPP && calls == 2);
    status = EIO;
    assert(dispatch(1) == EIO && calls == 3);
    gWifiRequest = nullptr;
    assert(dispatch(1) == ENXIO && calls == 3);
}
""", encoding="utf-8")
            self.run_model(Path(tmp), path)

    @unittest.skipUnless((UFS / "NativeUfs.cpp").is_file(), "set NX729J_UFS_SOURCE to pinned ShengUfs")
    def test_storage_hook(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp).resolve()
            src = folder / "drivers/ShengUfs"
            src.mkdir(parents=True)
            original = {}
            for name in ("NativeUfs.cpp", "SmmuTakeover.h"):
                original[name] = (UFS / name).read_bytes().replace(b"\r\n", b"\n")
                (src / name).write_bytes(original[name])
            self.assertEqual(hashlib.sha256(original["NativeUfs.cpp"]).hexdigest(),
                             "7fba7f220eae323f86a79d7a7a452db062250efcd621872f458974eedb6a18d3")
            patch = ROOT / "patches/nx729j-ufs.patch"
            subprocess.run(["git", "apply", patch], check=True, cwd=src)
            applied = (src / "NativeUfs.cpp").read_text(encoding="utf-8")
            self.assertNotIn("smmuBypassStream (0x1401", applied)
            self.assertNotIn("native_ufs_extra_atos[0] =", applied)
            self.assertNotIn("native_ufs_extra_stream = 0x80000000U", applied)
            self.assertNotIn("smmuOutputSize (", applied)
            self.assertIn("smmuBypassStream (0x60, gHost.smmuMap", applied)
            self.assertIn("if (ok && !(idr0 & (1U << 26)))", applied)
            before = original["NativeUfs.cpp"].decode("utf-8")
            # Leave the entire UFS host path, including its live DMA setup,
            # and all later display, log and storage operations unchanged.
            begin = "static void write32 (uintptr_t base, unsigned offset, uint32_t value)"
            end = "  gHost.smmu = gHost.smmuMap->getVirtualAddress ();"
            self.assertEqual(applied[applied.index(begin):applied.index(end) + len(end)],
                             before[before.index(begin):before.index(end) + len(end)])
            display = "  // The display's streams"
            self.assertEqual(applied[applied.index(display):], before[before.index(display):])
            begin = applied.index("  uint32_t wifi = 0, kiwi = 0;")
            hook = applied[begin:applied.index(display)]
            model = folder / "early.cpp"
            model.write_text("""
#include <assert.h>
#include <stdint.h>
#include <string.h>
struct { uintptr_t smmu; } gHost{0x12345000};
static uint32_t stage, mode, calls;
static bool PE_parse_boot_argn(const char *key, uint32_t *value, unsigned bytes) {
    assert(bytes == sizeof(*value));
    if (!strcmp(key, "wifi")) *value = stage;
    else { assert(!strcmp(key, "nx-kiwi")); *value = mode; }
    return true;
}
static void scan(uintptr_t address) { assert(address == gHost.smmu); ++calls; }
static void (*nx729j_scan_usb_smmu)(uintptr_t);
static void (*nx729j_wifi_smmu)(uintptr_t);
static void early() {
""" + hook + """
}
int main() {
    for (stage = 0; stage < 7; ++stage) {
        for (mode = 0; mode < 6; ++mode) {
            calls = 0;
            nx729j_scan_usb_smmu = nullptr; early(); assert(!calls);
            nx729j_scan_usb_smmu = scan; early();
            assert(calls == unsigned(stage == 1 && mode == 4));
            nx729j_scan_usb_smmu = nullptr;
            calls = 0;
            nx729j_wifi_smmu = scan; early();
            assert(calls == unsigned(stage == 5));
            nx729j_wifi_smmu = nullptr;
        }
    }
}
""", encoding="utf-8")
            self.run_model(folder, model)
            subprocess.run(["git", "apply", "-R", patch], check=True, cwd=src)
            for name, data in original.items():
                self.assertEqual((src / name).read_bytes().replace(b"\r\n", b"\n"), data)
