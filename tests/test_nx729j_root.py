import runpy
import tempfile
from pathlib import Path
import tomllib
import unittest


ROOT = Path(__file__).resolve().parents[1]
CHECK = runpy.run_path(str(ROOT / "scripts/nx729j-root.py"))


def stage_config(args):
    return f'''[boot]
timeout = -1

[[entry]]
id = "xnu"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{args}"

[[entry]]
id = "install"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{args}"
confirm = "Erase macOS Data and initialize it from this installation seed?"
confirm_titles = ["Erase Data and boot"]
confirm_args = ["data-reset=1"]
'''


class StageMenu(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        board = tomllib.loads((ROOT / "board.toml").read_text())
        profile = CHECK["PROFILE"]
        cls.args = " ".join(board["os_overrides"][profile]["payload"]["kernel_args"])
        _, cls.headers = CHECK["policies"]()

    def check(self, args):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            (folder / "unixnu.toml").write_text(stage_config(args))
            (folder / "kernel.macho.vroot").write_bytes(b"".join(self.headers))
            CHECK["check_stage"](folder, self.headers)

    def test_accepts_readonly_default_and_confirmed_install(self):
        self.check(self.args)

    def test_rejects_wifi_power_from_normal_entry(self):
        for replacement in ("wifi=2", "wifi=0 wifi=0", "wifi=0 nx-wcn-power=1", "wifi=0 wifi-aj=1",
                            "wifi=0 nx-dma=1", "wifi=0 nx-kiwi=4", "wifi=0 nx-rails=1", "wifi=0 nx-lfw=1"):
            with self.subTest(replacement=replacement), self.assertRaisesRegex(ValueError, "wifi|unsafe"):
                self.check(self.args.replace("wifi=0", replacement))

    def test_rejects_overflow_on_confirm(self):
        # Exactly 1000 bytes fits, including the separator before data-reset.
        limit = 1000 - len(" data-reset=1")
        padded = self.args + " x=" + "1" * (limit - len(self.args) - 3)
        self.assertEqual(len(padded), limit)
        self.check(padded)
        with self.assertRaisesRegex(ValueError, "confirmed Data"):
            self.check(padded + "1")


if __name__ == "__main__":
    unittest.main()
