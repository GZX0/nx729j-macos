"""Offline vendor_boot fixtures. No device, ROM files or dtc required."""
import io
import os
from pathlib import Path
import runpy
import struct
import sys
import unittest


ROOT = Path(__file__).resolve().parents[1]
CORE = Path(os.environ.get("UNIXNU_ROOT", ROOT.parent / "UniXNU"))
if not (CORE / "scripts/unixnu/devicetree.py").is_file():
    raise unittest.SkipTest("set UNIXNU_ROOT to the UniXNU checkout for the DTB parser")
saved = sys.path[:]
try:
    CHECK = runpy.run_path(str(ROOT / "scripts/nx729j-adsp-irqs.py"))["check"]
finally:
    sys.path[:] = saved


def cells(*values):
    return struct.pack(f">{len(values)}I", *values)


def tree(*changes, a17=False):
    # Local phandles differ from the ROM. Include a nonzero PDC range base
    # and an inherited interrupt parent to exercise both translations.
    nodes = {
        "": {"compatible": "qcom,kalama", "#address-cells": 1, "#size-cells": 1, "interrupt-parent": 1},
        "/gic": {"compatible": "arm,gic-v3", "reg": (0x17100000, 0x10000),
                 "interrupt-controller": (), "#interrupt-cells": 3, "phandle": 1},
        "/pdc": {"compatible": "qcom,pdc", "reg": (0xb220000, 0x30000, 0x174000f0, 0x64),
                 "interrupt-controller": (), "#interrupt-cells": 2, "phandle": 2,
                 "qcom,pdc-ranges": (0, 480, 2, 2, 482, 92)},
        "/ipcc": {"compatible": "qcom,ipcc", "reg": (0x408000, 4096),
                  "interrupt-controller": (), "#interrupt-cells": 3, "phandle": 3,
                  "#mbox-cells": 2, "interrupts": (0, 229, 4)},
        "/smp": {"compatible": "qcom,smp2p", "qcom,smem": (443, 429), "qcom,local-pid": 0,
                 "qcom,remote-pid": 2, "mboxes": (3, 3, 2), "interrupt-parent": 3, "interrupts": (3, 2, 1)},
        "/smp/in": {"qcom,entry-name": "slave-kernel", "phandle": 4,
                    "interrupt-controller": (), "#interrupt-cells": 2},
        "/smp/out": {"qcom,entry-name": "master-kernel", "phandle": 5, "#qcom,smem-state-cells": 1},
        "/rsc": {"compatible": "qcom,rpmh-rsc", "label": "apps_rsc", "qcom,drv-count": 3,
                 "reg-names": "drv-0\0drv-1\0drv-2",
                 "reg": (0x17a00000, 0x10000, 0x17a10000, 0x10000, 0x17a20000, 0x10000),
                 "interrupts": (0, 3, 4, 0, 4, 4, 0, 5, 4)},
        "/rsc/drv": {"qcom,drv-id": 2, "qcom,tcs-offset": 0xd00},
        "/rsc/drv/channel@0": {"qcom,tcs-config": (2, 3, 0, 2, 1, 2, 3, 0, 4, 1)},
        "/rsc/drv/xo": {"compatible": "qcom,kalama-rpmh-clk", "#clock-cells": 1, "phandle": 6},
        "/rsc/drv/other": {"compatible": "qcom,kalama-rpmh-clk", "#clock-cells": 1, "phandle": 7},
        "/rsc/drv/cx": {"compatible": "qcom,rpmh-arc-regulator", "qcom,resource-name": "lcx.lvl"},
        "/rsc/drv/cx/out": {"phandle": 8},
        "/rsc/drv/mx": {"compatible": "qcom,rpmh-arc-regulator", "qcom,resource-name": "lmx.lvl"},
        "/rsc/drv/mx/out": {"phandle": 9},
        # Unrelated controllers, a disabled PCIe0, and clocks of mixed widths.
        "/camera": {"compatible": "qcom,rpmh-rsc", "label": "cam_rsc"},
        "/pcie1": {"compatible": "qcom,pci-msm", "cell-index": 1},
        "/off": {"compatible": "qcom,pci-msm", "cell-index": 0, "status": "disabled"},
        "/fixed": {"compatible": "fixed-clock", "#clock-cells": 0, "phandle": 10},
        "/gcc": {"#clock-cells": 2, "phandle": 11},
        "/pcie": {"compatible": "qcom,pci-msm", "cell-index": 0,
                  "clock-names": "fixed\0pcie_ref_clk_src\0aux", "clocks": (10, 6, 0, 11, 6, 0)},
        "/adsp": {"compatible": "qcom,kalama-adsp-pas",
                  "clock-names": "xo", "clocks": (6, 0), "reg-names": "mx\0cx",
                  "cx-supply": 8, "cx-uV-uA": (384, 0), "mx-supply": 9, "mx-uV-uA": (384, 0),
                  "interrupt-names": "wdog\0fatal\0handover\0ready\0stop-ack\0shutdown-ack",
                  "interrupts-extended": (2, 6, 1, 4, 0, 0, 4, 2, 0, 4, 1, 0, 4, 3, 0, 4, 7, 0),
                  "qcom,smem-state-names": "stop", "qcom,smem-states": (5, 0)},
        "/adsp/glink-edge": {"qcom,remote-pid": 2, "interrupt-parent": 3,
                              "interrupts": (3, 0, 1), "mboxes": (3, 3, 0)},
    }
    if a17:
        nodes["/pdc"]["qcom,pdc-ranges"] = (0, 480, 94, 94, 609, 31, 125, 63, 1, 126, 716, 12, 138, 251, 5)
        nodes["/adsp"]["reg"] = (0x3000000, 0x10000)
        nodes["/eud"] = {"compatible": "qcom,msm-eud", "reg": (0x88e0000, 0x2000),
                         "interrupt-parent": 2, "interrupts": (11, 4), "interrupt-names": "eud_irq"}
        nodes["/usb"] = {"compatible": "qcom,dwc-usb3-msm", "reg": (0xa600000, 0x100000),
                         "interrupts-extended": (1, 0, 130, 4, 2, 14, 1, 2, 15, 1, 2, 17, 4),
                         "interrupt-names": "pwr_event_irq\0dp_hs_phy_irq\0dm_hs_phy_irq\0ss_phy_irq"}
        for pin, addr in ((1, 0xc42d000), (3, 0xc432000)):
            nodes[f"/spmi{pin}"] = {"compatible": "qcom,spmi-pmic-arb", "reg": (addr, 0x4000),
                                    "interrupts-extended": (2, pin, 4), "interrupt-names": "periph_irq"}
        for i in range(3):
            nodes[f"/tsens{i}"] = {"compatible": "qcom,tsens-v2", "reg": (0xc271000 + 4096*i, 0x1ff),
                                   "interrupts": (0, 506 + i, 4, 0, 640 + i, 4),
                                   "interrupt-names": "uplow\0critical"}
    for path, key, value in changes:
        nodes[path][key] = value
    names = bytearray()
    tokens = bytearray()

    def emit(path):
        tokens.extend(cells(1) + path.split("/")[-1].encode() + b"\0")
        tokens.extend(bytes(-len(tokens) % 4))
        for key, value in nodes[path].items():
            if isinstance(value, str):
                data = value.encode() + b"\0"
            else:
                data = cells(*value) if isinstance(value, tuple) else cells(value)
            tokens.extend(cells(3, len(data), len(names)) + data)
            tokens.extend(bytes(-len(tokens) % 4))
            names.extend(key.encode() + b"\0")
        for child in nodes:
            if child and child.rsplit("/", 1)[0] == path:
                emit(child)
        tokens.extend(cells(2))

    emit("")
    tokens.extend(cells(9))
    end = 56 + len(tokens)
    return cells(0xd00dfeed, end + len(names), 56, end, 40, 17, 16, 0, len(names), len(tokens)) + bytes(16) + tokens + names


def image(*trees):
    header = bytearray(4096)
    struct.pack_into("<8sII", header, 0, b"VNDRBOOT", 4, 4096)
    struct.pack_into("<I", header, 24, 512)
    struct.pack_into("<II", header, 2096, 2128, sum(map(len, trees)))
    # The ramdisk carries decoy FDT magic outside the DTB section.
    return header + cells(0xd00dfeed) + bytes(4092) + b"".join(trees)


class AdspIrqs(unittest.TestCase):
    def test_a17_spi_word(self):
        good = tree(a17=True)
        report = CHECK(io.BytesIO(image(*([good]*7))), a17_spi_word=True)
        self.assertFalse(report["runtime_checked"])
        self.assertEqual(report["wiring"]["spi_word"], {
            "first_spi": 480, "last_spi": 511, "first_pin": 0, "last_pin": 31,
            "offset": 0x3c, "address": 0x1740012c, "pdc_rising": 0xc040,
            "pdc_high": 0x2080a, "direct_gic_high": 0x1c000000})
        self.assertNotIn("spi_word", CHECK(io.BytesIO(image(tree())))["wiring"])
        for count in (6, 8):
            with self.assertRaisesRegex(ValueError, "seven A17"):
                CHECK(io.BytesIO(image(*([good]*count))), a17_spi_word=True)

    def test_a17_spi_word_rejects_last_tree_aliases_and_drift(self):
        good = tree(a17=True)
        for change in (
            ("/pdc", "qcom,pdc-ranges", (0, 480, 31)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 31, 31, 512, 1)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 32, 31, 600, 1)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 32, 45, 511, 2)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 32, 53, 670, 0xffffffff)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 94, 94, 609, 31, 125, 63, 1, 126, 715, 12, 138, 251, 5)),
            ("/usb", "status", "disabled"),
            ("/usb", "reg", (0xa610000, 0x10000)),
            ("/usb", "interrupts-extended", (1, 0, 130, 4, 2, 14, 4, 2, 15, 1, 2, 17, 4)),
            ("/usb", "interrupts-extended", (1, 0, 130, 4, 2, 15, 1, 2, 14, 1, 2, 17, 4)),
            ("/usb", "interrupts-extended", (1, 0, 130, 4, 2, 14, 1, 2, 15, 1, 2, 17)),
            ("/usb", "interrupts", (0, 130, 4)),
            ("/spmi3", "interrupts-extended", (2, 1, 4)),
            ("/eud", "interrupts", (11, 1)),
            ("/tsens0", "interrupts", (0, 506, 1, 0, 640, 4)),
            ("/tsens1", "interrupts", (0, 507, 4, 0, 496, 4)),
            ("/tsens2", "interrupts-extended", (2, 28, 4)),
            ("/pcie", "interrupts", (0, 486, 1)),
            ("/pcie", "interrupts-extended", (2, 6, 1)),
            ("/pcie", "interrupt-map", (2, 6, 1)),
            ("/pcie", "interrupts-extended", ()),
        ):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "DTB 7:"):
                CHECK(io.BytesIO(image(*([good]*6), tree(change, a17=True))), a17_spi_word=True)

    def test_multiple_base_trees_and_named_irqs(self):
        result = CHECK(io.BytesIO(image(tree(), tree(("", "compatible", "qcom,kalamap")))))
        self.assertEqual(result["base_dtbs"], 2)
        self.assertFalse(result["runtime_checked"])
        self.assertFalse(result["overlays_applied"])
        self.assertEqual(result["wiring"]["wdog"], {"pdc_pin": 6, "rising": True, "spi": 486, "intid": 518,
                                                    "spi_offset": 0x3c, "spi_bit": 6})
        self.assertEqual(result["wiring"]["ipcc"]["intid"], 261)
        self.assertEqual(result["wiring"]["slave_bits"]["ready"], 1)
        self.assertEqual(result["wiring"]["slave_bits"]["handover"], 2)

    def test_named_rpmh_resources_and_variable_clock_cells(self):
        reordered = tree(
            ("/rsc", "reg-names", "drv-2\0drv-0\0drv-1"),
            ("/rsc", "reg", (0x17a20000, 0x10000, 0x17a00000, 0x10000, 0x17a10000, 0x10000)),
            ("/pcie", "clock-names", "aux\0fixed\0pcie_ref_clk_src"),
            ("/pcie", "clocks", (11, 6, 0, 10, 7, 0)),
            ("/adsp", "clock-names", "other\0xo"), ("/adsp", "clocks", (10, 7, 0)),
        )
        result = CHECK(io.BytesIO(image(tree(), reordered)))
        self.assertEqual(result["wiring"]["rsc"], {"drv": 2, "base": 0x17a20000, "tcs_offset": 0xd00,
                                                  "spi": 5, "intid": 37})
        self.assertEqual(result["wiring"]["shared_xo"], {"controller": "qcom,kalama-rpmh-clk", "id": 0,
                                                        "adsp": "xo", "pcie0": "pcie_ref_clk_src"})
        self.assertEqual(result["wiring"]["rails"], {"cx": {"resource": "lcx.lvl", "request": [384, 0]},
                                                    "mx": {"resource": "lmx.lvl", "request": [384, 0]}})
        other_id = tree(("/adsp", "clocks", (6, 1)), ("/pcie", "clocks", (10, 6, 1, 11, 6, 0)))
        with self.assertRaisesRegex(ValueError, "RPMh clock 0"):
            CHECK(io.BytesIO(image(other_id)))

    def test_drv2_active_slot_assignment_in_all_trees(self):
        good = tree()
        key = "qcom,tcs-config"
        for change in (
            ("/rsc/drv/channel@0", "status", "disabled"),
            ("/rsc/drv/channel@0", key, ()),
            ("/rsc/drv/channel@0", key, (0, 2, 2, 3, 1, 2, 3, 0, 4, 1)),
            ("/rsc/drv/channel@0", key, (2, 2, 0, 3, 1, 2, 3, 0, 4, 1)),
            ("/rsc/drv/channel@0", key, (2, 3, 0, 2, 1, 2, 3, 0)),
            ("/rsc/drv", key, (2, 3)),
            ("/rsc/drv/other", key, (2, 3)),
        ):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "DTB 7: .*DRV2 TCS"):
                CHECK(io.BytesIO(image(*([good] * 6), tree(change))))

    def test_wrong_rpmh_resources_rejected_in_last_tree(self):
        good = tree()
        for change in (
            ("/rsc", "label", "cam_rsc"),
            ("/camera", "label", "apps_rsc"),
            ("/rsc", "qcom,drv-count", 2),
            ("/rsc", "reg-names", "drv-2\0drv-1\0drv-0"),
            ("/rsc", "reg-names", "drv-2\0drv-1\0drv-2"),
            ("/rsc", "reg", (0x17a00000, 0x10000, 0x17a10000, 0x10000, 0x17a21000, 0x10000)),
            ("/rsc", "interrupt-parent", 3),
            ("/rsc", "interrupts", (0, 5, 4, 0, 4, 4, 0, 3, 4)),
            ("/rsc", "interrupts", (0, 3, 4, 0, 4, 4, 0, 5, 1)),
            ("/rsc/drv", "qcom,tcs-offset", 0xd04),
            ("/rsc/drv", "qcom,drv-id", 1),
            ("/rsc/drv", "status", "disabled"),
            ("/pcie", "status", "disabled"),
            ("/pcie", "cell-index", 1),
            ("/pcie1", "cell-index", 0),
            ("/pcie", "clock-names", "pcie_ref_clk_src\0fixed\0aux"),
            ("/pcie", "clock-names", "pcie_ref_clk_src\0pcie_ref_clk_src\0aux"),
            ("/pcie", "clocks", (10, 7, 0, 11, 6, 0)),  # same compatible, different provider
            ("/pcie", "clocks", (10, 6, 1, 11, 6, 0)),  # same provider, different clock
            ("/pcie", "clocks", (10, 6, 0, 11, 6)),
            ("/pcie", "clocks", (10, 6, 0, 11, 6, 0, 10)),
            ("/pcie", "clocks", (10, 6, 0)),
            ("/fixed", "#clock-cells", 1),
            ("/rsc/drv/xo", "compatible", "qcom,kalama-gcc"),
            ("/rsc/drv/xo", "status", "disabled"),
            ("/adsp", "clock-names", "xo_wrong"),
            ("/adsp", "clocks", (6, 1)),
            ("/adsp", "reg-names", "mx\0mx"),
            ("/adsp", "cx-supply", 9),
            ("/adsp", "mx-supply", 8),
            ("/rsc/drv/cx", "compatible", "qcom,rpmh-vrm-regulator"),
            ("/rsc/drv/cx", "qcom,resource-name", "cx.lvl"),
            ("/rsc/drv/mx/out", "status", "disabled"),
            ("/adsp", "mx-uV-uA", (384, 1)),
            ("/adsp", "cx-uV-uA", (383, 0)),
        ):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "DTB 7"):
                CHECK(io.BytesIO(image(*([good] * 6), tree(change))))

    def test_later_mismatch_is_not_silently_ignored(self):
        good = tree()
        for change in (
            ("/gic", "status", "disabled"),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 6)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 94, 6, 486, 1)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 94, 100, 486, 1)),
            ("/pdc", "qcom,pdc-ranges", (0, 479, 94)),
            ("/pdc", "reg", (0xb221000, 0x30000, 0x174000f0, 0x64)),
            ("/pdc", "reg", (0xb220000, 0x30000)),
            ("/pdc", "reg", (0xb220000, 0x30000, 0x174000fc, 0x64)),
            ("/pdc", "reg", (0xb220000, 0x30000, 0x174000f0, 0x3c)),
            ("/pdc", "reg", (0xb220000, 0x30000, 0x174000f0, 0x64, 0x17400100, 4)),
            ("/pdc", "qcom,scm-spi-cfg", ()),
            ("/pdc", "#interrupt-cells", 3),
            ("/ipcc", "interrupts", (0, 230, 4)),
            ("/ipcc", "interrupt-parent", 12),
            ("/adsp", "interrupt-names", "wdog\0fatal\0ready\0handover\0stop-ack\0shutdown-ack"),
            ("/adsp", "interrupt-names", "wdog\0fatal\0ready\0ready\0stop-ack\0shutdown-ack"),
            ("/adsp", "qcom,smem-states", (5, 1)),
            ("/adsp", "interrupts-extended", (2, 6, 4, 4, 0, 0, 4, 2, 0, 4, 1, 0, 4, 3, 0, 4, 7, 0)),
            ("/smp", "qcom,smem", (429, 443)),
            ("/smp/in", "linux,phandle", 6),
            ("/smp/out", "phandle", 4),
            ("/smp/out", "qcom,entry-name", "slave-kernel"),
            ("/adsp/glink-edge", "mboxes", (3, 3, 2)),
        ):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "DTB 2"):
                CHECK(io.BytesIO(image(good, tree(change), good)))

    def test_truncation_bounds_and_wrong_format(self):
        dtb = tree()
        valid = image(dtb)
        for data in (valid[:12], valid[:-1], image(), image(dtb, b"x"), image(dtb[:39]),
                     image(dtb[:4] + cells(0xffffffff) + dtb[8:]), b"ANDROID!" + valid[8:]):
            with self.subTest(size=len(data)), self.assertRaises(ValueError):
                CHECK(io.BytesIO(data))


if __name__ == "__main__":
    unittest.main()
