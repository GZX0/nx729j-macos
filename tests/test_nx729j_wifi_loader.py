"""Build the NX729J firmware callback with a synthetic, transformed WLFW transaction."""
import ast
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / "package"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


def transform(source):
    # The build script has top-level fetch/build actions. Execute only its pure helper.
    path = ROOT / "scripts/build-ath12k-wifi.py"
    tree = ast.parse(path.read_text(encoding="utf-8"))
    fn, = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == "nx729j_qmi"]
    namespace = {}
    exec(compile(ast.Module([fn], []), str(path), "exec"), namespace)
    return namespace["nx729j_qmi"](source)


# Synthetic C, with the driver's expected anchors. Fallback calls deliberately
# have no definitions, so any surviving generic lookup fails the strict build.
QMI = """
#include <errno.h>
#include "NxWifiFirmware.h"
enum { QMI_RESULT_SUCCESS_V01 = 0, ATH12K_QMI_BDF_TYPE_ELF = 1 };
struct ath12k_base { unsigned fault; const NxWifiCaps *caps; };
static int qmi_txn_init(unsigned fault) { return fault == 1 ? -1 : 0; }
static int qmi_txn_wait(unsigned fault) { return fault == 2 ? -2 : 0; }

int ath12k_qmi_request_target_cap(struct ath12k_base *ab)
{
    unsigned fault = ab->fault;
    const NxWifiCaps *caps = ab->caps;
    struct {
        struct { unsigned result, error; } resp;
        unsigned chip_info_valid, board_info_valid, soc_info_valid;
        struct { unsigned chip_id, chip_family; } chip_info;
        struct { unsigned board_id; } board_info;
        struct { unsigned soc_id; } soc_info;
    } resp = {{fault == 3, fault == 4}, fault != 5, fault != 6, fault != 7,
              {caps->chip, caps->family}, {caps->board}, {caps->soc}};
    int ret;
\tret = qmi_txn_init(fault);
    if (ret) goto out;
    ret = qmi_txn_wait(fault);
    if (ret) goto out;
    if (resp.resp.result != QMI_RESULT_SUCCESS_V01) {
        ret = -EINVAL;
        goto out;
    }
\tif (resp.chip_info_valid) {
        return 0;
    }
out:
    return ret;
}

int request(unsigned fault, const NxWifiCaps *caps) {
    struct ath12k_base ab = {fault, caps};
    return ath12k_qmi_request_target_cap(&ab);
}

extern int lookup(const char *name);
static int ath12k_core_fetch_board_data_api_1(struct ath12k_base *ab, int *bd, const char *name) {
    (void)ab;
    (void)bd;
    return lookup(name);
}
int fetch(int type, int transfer_error) {
    struct ath12k_base *ab = 0;
    int bd = 0, ret;
    if (type == ATH12K_QMI_BDF_TYPE_ELF)
        ret = ath12k_core_fetch_bdf(ab, &bd);
    else
        ret = ath12k_core_fetch_regdb(ab, &bd);
    if (ret) return ret;
    ret = transfer_error;
    if (ret < 0) {
\t\tif (type == ATH12K_QMI_BDF_TYPE_ELF) {
\t\t\tath12k_core_free_bdf(ab, &bd);
            retry_tablet("qmi fallback board.bin load");
        }
\t} else if (type == ATH12K_QMI_BDF_TYPE_ELF) {
        return 0;
    }
    return ret;
}
"""


class WifiLoader(unittest.TestCase):
    def test_only_api_one(self):
        text = transform(QMI)
        for name in ("regdb.bin", "board.bin"):
            self.assertEqual(text.count(f'ath12k_core_fetch_board_data_api_1(ab, &bd, "{name}")'), 1)
        for old in ("ath12k_core_fetch_bdf(", "ath12k_core_fetch_regdb(", "retry_tablet", "board-2.bin"):
            self.assertNotIn(old, text)
        self.assertEqual(text.count("nx_wlan_target_begin();"), 1)
        self.assertEqual(text.count("nx_wlan_target_accept(resp."), 1)
        with self.assertRaises(ValueError):
            transform(text)

    def test_reject_unexpected_source(self):
        for anchor in ("int ath12k_qmi_request_target_cap(", "ret = qmi_txn_init(", "ret = qmi_txn_wait(",
                       "resp.resp.result != QMI_RESULT_SUCCESS_V01", "if (resp.chip_info_valid) {",
                       "ath12k_core_fetch_bdf(", "ath12k_core_fetch_regdb(", "ath12k_core_free_bdf(",
                       "qmi fallback board.bin load", "} else if (type == ATH12K_QMI_BDF_TYPE_ELF)"):
            with self.subTest(anchor=anchor), self.assertRaises(ValueError):
                transform(QMI.replace(anchor, "changed"))
        for source in (QMI + QMI, QMI + "ret = ath12k_core_fetch_bdf(ab, &bd);",
                       QMI.replace("retry_tablet", " " * 901 + "retry_tablet"),
                       QMI.replace("ret = qmi_txn_wait(fault);", "").replace(
                           "out:", "ret = qmi_txn_wait(fault);\nout:")):
            with self.assertRaises(ValueError):
                transform(source)

    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_wlfw_and_loader(self):
        probe = (PKG / "WifiProbe.cpp").read_text(encoding="utf-8")
        begin = probe.index("nx_wifi::Loader nxLoader")
        path = probe.index("int pFwGet(", begin)
        firmware = probe.index("struct Fw {")
        lookup = probe.index("bool findFirmware(", firmware)
        callbacks = (probe[begin:probe.index("\n}", begin) + 2] + "\n"
                     + probe[path:probe.index("\n}", path) + 2] + "\n"
                     + probe[firmware:probe.index("\n}", lookup) + 2])
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "Callbacks.inc").write_text(callbacks, encoding="utf-8")
            (folder / "transaction.c").write_text(transform(QMI), encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            flags = ["-UNDEBUG", "-DNX729J_WCN=1", "-Wall", "-Wextra", "-Werror", "-I", PKG, "-I", folder]
            env = dict(os.environ, TMP=tmp, TEMP=tmp)
            objects = []
            for source in (PKG / "FatVolume.c", PKG / "NxWifiFirmware.c", folder / "transaction.c"):
                obj = folder / (source.stem + ".o")
                subprocess.run([*compiler, "-x", "c", "-std=c11", *flags, "-c", source, "-o", obj],
                               cwd=folder, env=env, check=True)
                objects.append(obj)
            exe = folder / ("loader.exe" if os.name == "nt" else "loader")
            subprocess.run([*compiler, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++", *flags,
                            ROOT / "tests/nx729j_wifi_loader.cpp", *objects, "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], cwd=folder, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
