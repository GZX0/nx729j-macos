"""Synthetic FAT32 and Apple device-tree fixtures, without any device identifiers."""
import hashlib
import mmap
from pathlib import Path
import runpy
import struct
import tomllib
import unittest
from unittest.mock import patch


module = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/nx729j_cutout.py"))
remove = module["remove_nx_cutout"]
ENTRY, START, SIZE = 1067552, 37580800, 19024
TABLES = (16384, 538624)


def prop(key, value):
    return struct.pack("<32sI", key, len(value)) + value + bytes(-len(value) % 4)


def node(name, props=(), children=()):
    return (struct.pack("<II", len(props) + 1, len(children)) + prop(b"name", name + b"\0")
            + b"".join(props) + b"".join(children))


OLED = prop(b"oled-display", struct.pack("<I", 1))
ROUND = prop(b"has-round-cornered-mac-display", struct.pack("<I", 1))
CUTOUT = prop(b"partially-occluded-display", struct.pack("<I", 1))
MAC_ART = prop(b"artwork-device-subtype", struct.pack("<I", 1986))
PLAIN_ART = prop(b"artwork-device-subtype", struct.pack("<I", 0))


def synthetic_tree(flags, fill=0):
    product = node(b"product", (*flags, prop(b"other", b"kept")))
    return node(b"device-tree", children=(node(b"first"), product, node(b"last", [prop(b"pad", bytes(fill))])))


def layout(fat, tree):
    struct.pack_into("<HBHB", fat, 11, 512, 4, 32, 2)
    struct.pack_into("<II", fat, 32, 524288, 1020)
    struct.pack_into("<I", fat, 44, 2)
    for at, name, cluster in ((1060896, b"EFI        ", 3), (1063008, b"UNIXNU     ", 4),
                              (1065056, b"PAYLOADS   ", 5)):
        struct.pack_into("<11sB14xH", fat, at, name, 0x10, cluster)
    name = "kernel.macho.adt\0".encode("utf-16le").ljust(52, b"\xff")
    for at, seq, part in ((ENTRY-64, 0x42, name[26:]), (ENTRY-32, 1, name[:26])):
        struct.pack_into("<B10sBBB12sH4s", fat, at, seq, part[:10], 15, 0, 0xa6, part[10:22], 0, part[22:])
    struct.pack_into("<11sBBB7HI", fat, ENTRY, b"KERNEL~1ADT", 0x20, 0, 0, 0, 33, 33, 0, 0, 33, 17834, SIZE)
    for table in TABLES:
        struct.pack_into("<4I", fat, table+8, *([0x0fffffff] * 4))
        struct.pack_into("<10I", fat, table+17834*4, *range(17835, 17844), 0x0fffffff)
    fat[START:START+SIZE] = tree
    fat[START-1] = fat[START+20480] = 0xa5


class CameraCutout(unittest.TestCase):
    def test_macos_board_uses_confirmed_display_profile(self):
        root = Path(__file__).resolve().parents[1]
        board = tomllib.loads((root / "board.toml").read_text(encoding="utf-8"))
        profile = board["os_overrides"]["macos-27.3-26C5035r"]
        self.assertIn("adt.product.u32.partially-occluded-display", profile["remove"])
        override = profile["adt"]["product"]["u32"]
        self.assertEqual(override["artwork-device-subtype"], 0)
        self.assertIs(type(override["artwork-device-subtype"]), int)
        for name in ("partially-occluded-display", "oled-display", "has-round-cornered-mac-display"):
            self.assertNotIn(name, override)
        self.assertNotIn("artwork-device-subtype", board["adt"]["product"]["u32"])

    def setUp(self):
        flags = (OLED, ROUND, CUTOUT)
        fill = SIZE - len(synthetic_tree(flags))
        self.original = synthetic_tree(flags, fill)
        self.expected = synthetic_tree((OLED, ROUND), fill)
        # Sparse mapping, only the tested sectors and clusters are touched.
        self.fat = mmap.mmap(-1, 256 << 20)
        self.addCleanup(self.fat.close)
        layout(self.fat, self.original)
        pins = patch.dict(remove.__globals__, _TREE_SHA256=hashlib.sha256(self.original).hexdigest(),
                          _RESULT_SHA256=hashlib.sha256(self.expected).hexdigest())
        pins.start()
        self.addCleanup(pins.stop)

    def snapshot(self):
        return self.fat[:ENTRY+64], self.fat[START-1:START+20481]

    def reject(self):
        before = self.snapshot()
        with self.assertRaises(ValueError):
            remove(self.fat)
        self.assertEqual(self.snapshot(), before)

    def test_only_cutout_removed_with_no_reallocation(self):
        old, _ = self.snapshot()
        self.assertIsNone(remove(self.fat))
        header, extent = self.snapshot()
        self.assertEqual(header, old[:ENTRY+28] + struct.pack("<I", SIZE-40) + old[ENTRY+32:])
        self.assertEqual(extent, b"\xa5" + self.expected.ljust(20480, b"\0") + b"\xa5")
        self.assertEqual(len(self.fat), 256 << 20)
        self.reject()  # already patched

    def test_bad_fat_or_digest_never_commits(self):
        with self.assertRaises(ValueError):
            remove(bytearray(4096))
        for offset in (11, 36, 44, 1060896, 1063008, 1065056, ENTRY-45, ENTRY, ENTRY+11, ENTRY+20,
                       ENTRY+26, ENTRY+28, START, START+SIZE-1, START+SIZE, START+20479,
                       TABLES[0]+17834*4, TABLES[1]+17843*4):
            with self.subTest(offset=offset):
                self.fat[offset] ^= 1
                self.reject()
                self.fat[offset] ^= 1
        for cluster, link in ((5, 6), (17834, 17837), (17843, 17844), (17800, 17835)):
            with self.subTest(cluster=cluster):
                prior, = struct.unpack_from("<I", self.fat, TABLES[0]+cluster*4)
                for table in TABLES:
                    struct.pack_into("<I", self.fat, table+cluster*4, link)
                self.reject()
                for table in TABLES:
                    struct.pack_into("<I", self.fat, table+cluster*4, prior)
        with patch.dict(remove.__globals__, _RESULT_SHA256="0"*64):
            self.reject()

    def test_plain_artwork_is_opt_in_and_preserves_rounded_oled(self):
        strip = module["_without_cutout"]
        for flags in ((MAC_ART, OLED, ROUND, CUTOUT), (CUTOUT, MAC_ART, OLED, ROUND)):
            tree = synthetic_tree(flags, SIZE - len(synthetic_tree(flags)))
            baseline = strip(tree)
            expected = baseline.replace(MAC_ART, PLAIN_ART)
            self.assertIn(MAC_ART, baseline)
            self.assertIn(OLED, expected)
            self.assertIn(ROUND, expected)
            self.assertEqual(strip(tree, plain_artwork=True), expected)
            layout(self.fat, tree)
            with patch.dict(remove.__globals__, _TREE_SHA256=hashlib.sha256(tree).hexdigest(),
                            _PLAIN_SHA256=hashlib.sha256(expected).hexdigest()):
                remove(self.fat, plain_artwork=True)
            self.assertEqual(self.fat[START:START+SIZE], expected + bytes(40))
        for bad in (self.original, tree.replace(MAC_ART, PLAIN_ART), tree.replace(MAC_ART, ROUND)):
            with self.assertRaises(ValueError):
                strip(bad, plain_artwork=True)

    def test_malformed_tree_or_wrong_node(self):
        strip = module["_without_cutout"]
        product = node(b"product", (OLED, ROUND, CUTOUT))
        valid = node(b"device-tree", children=(product,))
        self.assertEqual(strip(valid), node(b"device-tree", children=(node(b"product", (OLED, ROUND)),)))
        for bad in (valid[:-1], valid + bytes(4), valid.replace(b"product", b"pretend"),
                    valid.replace(CUTOUT, CUTOUT[:-4]+bytes(4)), valid.replace(ROUND, ROUND[:-4]+bytes(4)),
                    valid.replace(OLED, OLED[:-4]+bytes(4)), valid.replace(b"name\0", b"nameX"),
                    node(b"device-tree", children=(product, product)),
                    node(b"device-tree", children=(node(b"outer", children=(product,)),)),
                    synthetic_tree((OLED, ROUND, CUTOUT, CUTOUT)), synthetic_tree((OLED, ROUND)),
                    synthetic_tree((OLED, ROUND, prop(b"partially-occluded-display", b"\x01"))),
                    struct.pack("<I", 0xffffffff) + valid[4:], valid[:4]+struct.pack("<I", 0xffffffff)+valid[8:]):
            with self.assertRaises(ValueError):
                strip(bad)
