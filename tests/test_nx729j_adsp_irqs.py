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


def tree(change=None):
    # Local phandles differ from the ROM. Include a nonzero PDC range base
    # and an inherited interrupt parent to exercise both translations.
    nodes = {
        "": {"compatible": "qcom,kalama", "#address-cells": 1, "#size-cells": 1, "interrupt-parent": 1},
        "/gic": {"compatible": "arm,gic-v3", "reg": (0x17100000, 0x10000),
                 "interrupt-controller": (), "#interrupt-cells": 3, "phandle": 1},
        "/pdc": {"compatible": "qcom,pdc", "reg": (0xb220000, 0x30000),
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
        "/adsp": {"compatible": "qcom,kalama-adsp-pas",
                  "interrupt-names": "wdog\0fatal\0handover\0ready\0stop-ack\0shutdown-ack",
                  "interrupts-extended": (2, 6, 1, 4, 0, 0, 4, 2, 0, 4, 1, 0, 4, 3, 0, 4, 7, 0),
                  "qcom,smem-state-names": "stop", "qcom,smem-states": (5, 0)},
        "/adsp/glink-edge": {"qcom,remote-pid": 2, "interrupt-parent": 3,
                              "interrupts": (3, 0, 1), "mboxes": (3, 3, 0)},
    }
    if change:
        path, key, value = change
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
    def test_multiple_base_trees_and_named_irqs(self):
        result = CHECK(io.BytesIO(image(tree(), tree(("", "compatible", "qcom,kalamap")))))
        self.assertEqual(result["base_dtbs"], 2)
        self.assertFalse(result["runtime_checked"])
        self.assertFalse(result["overlays_applied"])
        self.assertEqual(result["wiring"]["wdog"], {"pdc_pin": 6, "rising": True, "spi": 486, "intid": 518})
        self.assertEqual(result["wiring"]["ipcc"]["intid"], 261)
        self.assertEqual(result["wiring"]["slave_bits"]["ready"], 1)
        self.assertEqual(result["wiring"]["slave_bits"]["handover"], 2)

    def test_later_mismatch_is_not_silently_ignored(self):
        good = tree()
        for change in (
            ("/gic", "status", "disabled"),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 6)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 94, 6, 486, 1)),
            ("/pdc", "qcom,pdc-ranges", (0, 480, 94, 100, 486, 1)),
            ("/pdc", "qcom,pdc-ranges", (0, 479, 94)),
            ("/pdc", "reg", (0xb221000, 0x30000)),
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
