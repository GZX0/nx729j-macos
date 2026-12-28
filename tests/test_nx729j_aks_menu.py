"""Synthetic R5 boot menu and FAT readback checks, no phone or private image."""
from pathlib import Path
import runpy
import struct
import tomllib
import unittest
from unittest.mock import patch


HERE = Path(__file__).resolve().parent
aks = runpy.run_path(str(HERE.parent / "scripts/nx729j-aks-menu.py"))
wifi = aks["wifi"]
fixture = runpy.run_path(str(HERE / "test_nx729j_wifi_image.py"))["r5_source_menu"]
R5 = wifi["edit_menu"](fixture(), revision=5)


class KeyStoreMenu(unittest.TestCase):
    def test_ssh_is_opt_in_only_on_r5_and_keystore(self):
        previous = aks["edit_menu"](R5)
        self.assertNotIn(b"enable-jobs", previous)
        ssh = aks["edit_menu"](R5, ssh_on_boot=True)
        self.assertEqual(len(ssh), 5780)
        old, new = (tomllib.loads(v.decode()) for v in (previous, ssh))
        self.assertEqual(new["boot"], old["boot"])
        self.assertEqual(new["kits"], old["kits"])
        self.assertEqual([len(e["args"]) for e in new["entry"][:-1]], [962, 975, 996, 999, 996])
        self.assertEqual(ssh.count(b"enable-jobs=com.openssh.sshd"), 2)
        for ix, (before, after) in enumerate(zip(old["entry"], new["entry"])):
            if ix not in (1, 4):
                self.assertEqual(after, before)
                continue
            args = [a for a in before["args"].split()
                    if a not in ("fb-half=0", "fb-bgra=1", "dpu-ubwc=0", "dpu-vblank=0")]
            title = "macOS - WCN7850 R5 SSH" if ix == 1 else before["title"]
            self.assertEqual(after, dict(before, title=title, args=" ".join(args + ["enable-jobs=com.openssh.sshd"])))
        self.assertEqual(new["entry"][1]["args"],
                         new["entry"][4]["args"].replace(" offline-key-events=1", ""))
        with self.assertRaises(ValueError):
            wifi["ssh_menu"](ssh)

    def test_only_fifth_item_added(self):
        new = aks["edit_menu"](R5)
        before, after = (tomllib.loads(m.decode()) for m in (R5, new))
        at = R5.rindex(b"[[entry]]")
        self.assertTrue(new.startswith(R5[:at]) and new.endswith(R5[at:]))
        self.assertEqual(len(new), 5782)
        self.assertLessEqual(len(new), 3 * wifi["CLUSTER"])
        self.assertEqual(after["boot"]["default"], "shutdown")
        self.assertEqual([len(e["args"]) for e in after["entry"][:-1]], [962, 990, 996, 999, 987])
        added = after["entry"].pop(4)
        self.assertEqual(after, before)
        record = before["entry"][1]
        expected = record["args"].replace(" dpu-ubwc=0 dpu-vblank=0", "") + " offline-key-events=1"
        self.assertEqual(added, dict(record, id="keystore", title="macOS - KeyStore SSH", args=expected))
        self.assertNotIn(b"reset", new)
        self.assertEqual(new.count(b"offline-key-events="), 1)

    def test_fail_closed_on_changed_or_already_modified_source(self):
        for old, new in ((b"aks=1", b"aks=0"), (b"wifi=5", b"wifi=0"), (b"log-wifi=1", b"log-wifi=0"),
                         (b"nx-touch=2", b"nx-touch=0"), (b"dpu-scanout=0", b"dpu-scanout=2"),
                         (b"data-persist=2", b"data-reset=1"), (b"aks-keybag=1", b"passcode-reset=1"),
                         (b"aks-sls=3", b"aks-sls=3 aks-screen-lock=0"),
                         (b'fallback_timeout=120', b'fallback_timeout=1'),
                         (b'default = "shutdown"', b'default = "record"')):
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, "unexpected R5 menu"):
                aks["edit_menu"](R5.replace(old, new))
        with self.assertRaises(ValueError):
            aks["edit_menu"](aks["edit_menu"](R5))

    def test_reject_other_image_and_existing_output(self):
        path = Path(__file__)
        with self.assertRaisesRegex(ValueError, "unexpected build"):
            aks["build"](path)
        with self.assertRaisesRegex(ValueError, "overwrite"):
            aks["build"](path, path)

    def test_only_last_cluster_and_file_length_can_change(self):
        # Use the real FAT reader on a tiny mock volume with disjoint extents.
        cells = [5, 6, 9]
        links = [0] * 12
        links[5], links[6], links[9] = 6, 9, wifi["END"]
        pos, name = wifi["MENU"]
        size, offset = wifi["CLUSTER"], wifi["offset"]
        raw = bytearray(offset(12))
        raw[pos:pos + len(name)] = name
        struct.pack_into("<HI", raw, pos + 26, cells[0], len(R5))
        for i, c in enumerate(cells):
            raw[offset(c):offset(c) + size] = R5[i * size:(i + 1) * size].ljust(size, b"\0")
        original = bytes(raw)
        digest = wifi["sha"](raw)
        with patch.dict(wifi, tables=lambda _: links):
            raw[offset(10) - 1] = 1
            with self.assertRaisesRegex(ValueError, "slack"):
                aks["update_fat"](raw)
            raw[:] = original
            edits = aks["update_fat"](raw)
            self.assertEqual(edits, (cells, R5, aks["edit_menu"](R5)))
            self.assertEqual(raw[:pos + 28], original[:pos + 28])
            self.assertEqual(raw[pos + 32:offset(9)], original[pos + 32:offset(9)])
            self.assertEqual(raw[offset(10):], original[offset(10):])
            for index in (0, pos + 14, offset(8), offset(9) + 100, offset(10) - 1):
                corrupt = raw.copy()
                corrupt[index] ^= 1
                with self.subTest(index=index), self.assertRaises(ValueError):
                    aks["verify_fat"](corrupt, digest, *edits)
            aks["verify_fat"](raw, digest, *edits)
            self.assertEqual(raw, original)
            edits = aks["update_fat"](raw, ssh_on_boot=True)
            self.assertEqual(edits, (cells, R5, aks["edit_menu"](R5, ssh_on_boot=True)))
            self.assertNotEqual(raw[offset(5):offset(7)], original[offset(5):offset(7)])
            self.assertEqual(raw[offset(7):offset(9)], original[offset(7):offset(9)])
            for index in (offset(5), offset(6), offset(8), offset(9), offset(10) - 1):
                corrupt = raw.copy()
                corrupt[index] ^= 1
                with self.subTest(index=index), self.assertRaises(ValueError):
                    aks["verify_fat"](corrupt, digest, *edits)
            aks["verify_fat"](raw, digest, *edits)
            self.assertEqual(raw, original)


if __name__ == "__main__":
    unittest.main()
