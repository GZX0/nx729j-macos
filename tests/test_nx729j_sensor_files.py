"""Host-only SSC reverse file RPCs with privately owned input and reply memory."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
VENDOR = runpy.run_path(str(ROOT / "scripts/nx729j_vendor.py"))
IMAGE = Path(os.environ.get("NX729J_ADSP_MODEM", "missing")).with_name("super.img")
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
SHA = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_size_t, c.c_void_p)
Board = c.c_uint32 * 6
DIR = b"/vendor/etc/sensors/config"
CONF = b"/vendor/etc/sensors/sns_reg_config"
SOC = b"/sys/devices/soc0/"
PERSIST = b"/mnt/vendor/persist/sensors/registry/registry"
BASE = 0x10000


@SHA
def digest(p, size, out):
    c.memmove(out, hashlib.sha256(c.string_at(p, size)).digest(), 32)
    return 0


def words(*values):
    return struct.pack("<"+"I"*len(values), *values)


def sections(items):
    msg = bytearray()
    for b in items:
        msg.extend(words(len(b)))
        if b:
            msg.extend(bytes(-len(msg) % 8))
            msg.extend(b)
    return bytes(msg)


@unittest.skipUnless(CXX, "C++17 compiler required")
class Files(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None)
        cls.addClassCleanup(folder.cleanup)
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        lib = Path(folder.name) / ("nxsensorfiles.dll" if os.name == "nt" else "nxsensorfiles.so")
        opts = ["-dynamiclib"] if sys.platform == "darwin" else ["-shared"]
        opts += ["-Wl,--export-all-symbols"] if os.name == "nt" else ["-fPIC"]
        subprocess.run([*compiler, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                        "-Wall", "-Wextra", "-Werror", "-O2", *opts, "-I", ROOT / "package",
                        ROOT / "tests/nx729j_sensor_files.cpp", "-o", lib], cwd=folder.name, check=True,
                       env=dict(os.environ, TMP=folder.name, TEMP=folder.name))
        cls.api = a = c.CDLL(str(lib))
        if os.name == "nt":
            import _ctypes
            cls.addClassCleanup(_ctypes.FreeLibrary, a._handle)
        a.nx_mount.argtypes = [c.POINTER(c.c_uint32), c.c_void_p, c.c_size_t, SHA]
        a.nx_close.argtypes = []
        a.nx_close.restype = None
        a.nx_dispatch.argtypes = [c.POINTER(c.c_uint32), c.c_int, c.c_void_p, c.c_size_t,
                                  c.c_uint32, c.c_uint32, c.c_uint32, c.POINTER(c.c_uint32)]
        a.old_dispatch.argtypes = a.nx_dispatch.argtypes[2:3] + a.nx_dispatch.argtypes[-3:]
        cls.packs = {}
        if IMAGE.is_file():
            with IMAGE.open("rb") as f:
                cls.raw = VENDOR["Vendor"](VENDOR["Sparse"](f)).sensors()
            cls.packs = VENDOR["sensor_packs"](cls.raw)

    def setUp(self):
        self.heap = c.create_string_buffer(BASE*4)
        self.id = Board(19, 519, 0x20000, 8, 0x10000, 0)
        self.addCleanup(self.api.nx_close)

    def mount(self, soc=519, major=2):
        if not self.packs:
            self.skipTest("local A17 image required")
        self.api.nx_close()
        self.id[1], self.id[2] = soc, major<<16
        self.buf = c.create_string_buffer(self.packs[soc])
        self.assertTrue(self.api.nx_mount(self.id, self.buf, len(self.buf)-1, digest))

    def request(self, mid, args=(), sizes=(), fail=False, *, handle=16, up=True, extra=b"", heap_len=BASE*4,
                legacy=False, flags=0, counts=None, raw=None):
        req = sections(args)+words(*sizes)+extra if raw is None else raw
        self.assertLessEqual(len(req), BASE)
        self.heap[BASE*2:BASE*2+len(req)] = req
        ins, outs = counts or (len(args), len(sizes))
        sc = mid<<24 | ins<<16 | outs<<8 | flags
        n = c.c_uint32(888)
        if legacy:
            rc = self.api.old_dispatch(self.heap, sc, len(req), c.byref(n))
        else:
            rc = self.api.nx_dispatch(self.id, up, self.heap, heap_len, handle, sc, len(req), c.byref(n))
        self.assertEqual(rc != 0, fail, (mid, rc))
        if fail:
            self.assertEqual(n.value, 0)
            return
        data = self.heap[BASE:BASE+n.value]
        fields, offset = [], 0
        for size in sizes:
            self.assertEqual(struct.unpack_from("<I", data, offset)[0], size)
            offset += 4
            if size:
                offset += -offset % 8
            fields.append(data[offset:offset+size])
            offset += size
        self.assertEqual(offset, len(data))
        return fields

    def open(self, name, mode=b"rb", fail=False, env=False):
        args = [words(0)] + ([b"path\0", b";\0"] if env else []) + [name+b"\0", mode+b"\0"]
        fd = self.request(19 if env else 0, args, [4], fail)
        if not fail:
            self.assertNotEqual(fd[0], words(0))
            return fd[0]

    def stat(self, name, size, directory=False):
        st, = self.request(31, [words(31), name+b"\0"], [96])
        self.assertEqual(struct.unpack_from("<Q", st, 40)[0], size)
        self.assertEqual(struct.unpack_from("<I", st, 24)[0], 0o40555 if directory else 0o100444)

    def read(self, name, data):
        self.stat(name, len(data))
        self.assertEqual(self.request(22, [words(0), name+b"\0"], [1]), [b"\x01"])
        fd = self.open(name)
        self.assertEqual(self.request(10, [fd], [8]), [words(len(data), 0)])
        self.assertEqual(self.request(12, [fd], [4]), [words(0)])
        for at in range(0, len(data)+1, 997):
            result, block = self.request(4, [fd+words(997)], [8, 997])
            expect = data[at:at+997]
            self.assertEqual(result, words(len(expect), int(len(expect)<997)))
            self.assertTrue(block == expect.ljust(997, b"\0"))
        self.assertEqual(self.request(12, [fd], [4]), [words(1)])
        self.request(11, [fd])
        self.assertEqual(self.request(12, [fd], [4]), [words(0)])
        self.request(3, [fd])
        self.request(4, [fd+words(1)], [8, 1], True)
        self.request(3, [fd], fail=True)

    def test_offline(self):
        self.request(0, [words(0), CONF+b"\0", b"rb\0"], [4], True)
        self.assertFalse(self.api.nx_mount(self.id, None, 0, digest))
        self.assertFalse(self.api.nx_mount(self.id, c.create_string_buffer(131415), 131415, digest))
        self.request(29, legacy=True)
        self.assertEqual(self.request(0, [words(0), b"test\0", b"w\0"], [4], legacy=True), [words(1)])

    def test_all_files(self):
        for soc in (519, 536):
            for rev in (1, 2):
                self.mount(soc, rev)
                info = self.request(0, [words(0), b"apps_std\0"], [8, 16], handle=0)
                self.assertEqual(info[0], words(16, 0))
                fields = {b"hw_platform":b"MTP\n", b"platform_subtype":b"Unknown\n",
                          b"platform_subtype_id":b"0\n", b"platform_version":b"65536\n",
                          b"soc_id":f"{soc}\n".encode(), b"revision":f"{rev}.0\n".encode()}
                for field, data in fields.items():
                    self.read(SOC+field, data)
                self.read(CONF, self.raw["sns_reg_config"])
                self.stat(DIR, 0, True)
                dh, = self.request(26, [words(0), DIR+b"/\0"], [8])
                names = []
                for i in range(53):
                    record, = self.request(28, [dh], [264])
                    if record[260:] == words(1):
                        break
                    self.assertEqual(record[:4], words(i+1))
                    names.append(record[4:260].split(b"\0", 1)[0])
                self.request(27, [dh])
                self.request(28, [dh], [264], True)
                self.assertEqual(names, sorted(set(names)))
                self.assertEqual(len(names), 51 if soc == 519 else 50)
                for name in names:
                    self.read(DIR+b"/"+name, self.raw[name.decode()])
                for name in self.raw:
                    if name.endswith(".json") and name.encode() not in names:
                        self.open(DIR+b"/"+name.encode(), fail=True)
                self.assertTrue(self.buf.raw[:-1] == self.packs[soc])

    def test_no_mutations_or_aliases(self):
        self.mount()
        for path in (PERSIST, PERSIST+b"/one", SOC+b"serial_number", b"sys/devices/soc0/revision",
                     b"../"+CONF, CONF+b"\0more", CONF+b"/", b"./"+CONF, b"/"+CONF,
                     DIR+b"/../sns_reg_config", CONF[1:], DIR+b"//kailua_ak991x_0.json",
                     b"/vendor/etc/sensors/config/kailua_ak991x_0.JSON", b"a"*160):
            self.open(path, fail=True)
            self.open(path, fail=True, env=True)
            self.request(31, [words(31), path+b"\0"], [96], True)
        for mode in (b"", b"a", b"r+", b"wb", b"w+", b"r\0w", b"rb+", b"rw", b"other"):
            self.open(CONF, mode=mode, fail=True)
        for mid in (5, 15, 16, 17, 18, 23, 24, 29, 30):
            self.request(mid, [words(1, 2), CONF+b"\0"], [8], True)
        for sub in (32, 33):
            self.request(31, [words(sub), CONF+b"\0"], [96], True)
        self.request(0, [words(0), b"adspmsgd_apps\0"], [8, 16], True, handle=0)
        self.request(0, fail=True, handle=32)
        self.request(26, [words(0), PERSIST+b"\0"], [8], True)
        self.read(CONF, self.raw["sns_reg_config"])

    def test_identity_and_release(self):
        self.mount()
        self.assertFalse(self.api.nx_mount(self.id, self.buf, len(self.buf)-1, digest))
        for index in range(6):
            self.mount()
            fd = self.open(CONF, env=True)
            self.id[index] ^= 1
            self.request(10, [fd], [8], True)
            self.id[index] ^= 1
            self.open(CONF, fail=True)
        self.mount()
        fd = self.open(CONF, mode=b"r")
        self.request(10, [fd], [8], True, up=False)
        self.request(10, [fd], [8], True)
        self.mount()
        self.request(10, [fd], [8], True)
        handles = [self.open(CONF) for _ in range(16)]
        self.assertEqual(len(set(handles)), 16)
        self.open(CONF, fail=True)
        self.request(3, [handles[2]])
        self.assertEqual(self.open(CONF), handles[2])
        self.api.nx_close()
        for index, value in enumerate((5, 536, 0x20001, 11, 2, 1)):
            save, self.id[index] = self.id[index], value
            self.assertFalse(self.api.nx_mount(self.id, self.buf, len(self.buf)-1, digest))
            self.id[index] = save
        for at in (0, 127, len(self.buf)-2):
            self.buf[at] = self.buf[at][0] ^ 1
            self.assertFalse(self.api.nx_mount(self.id, self.buf, len(self.buf)-1, digest))
            self.buf[at] = self.buf[at][0] ^ 1

    def test_frames(self):
        self.mount()
        for flags in (1, 128, 1<<31):
            self.request(22, [words(0), CONF+b"\0"], [1], True, flags=flags)
        self.request(22, [words(0), CONF+b"\0"], [1], True, extra=b"\0")
        self.request(22, [words(0), CONF+b"\0"], [1], True, heap_len=BASE*4-1)
        for size in (BASE, 0xffffffff):
            self.request(22, [words(0), CONF+b"\0"], [size], True)
            self.request(22, fail=True, raw=words(size), counts=(2, 1))
        for mid in (8, 10):
            self.request(mid, [b"\1"], [8], True)
        fd = self.open(CONF)
        self.request(20, [fd+words(1)], [4,1], True)
        self.request(4, [fd+words(2)], [8,1], True)
        self.request(9, [fd+words(0xffffffff,0)], fail=True)
        self.request(9, [fd+words(0,3)], fail=True)
        reply = self.request(20, [fd+words(32)], [4,32])
        self.assertEqual(reply, [words(0), b"version=31\n".ljust(32,b"\0")])
        self.assertEqual(self.request(8, [fd], [4]), [words(11)])
        self.request(9, [fd+words(1,0)])
        self.assertEqual(self.request(8, [fd], [4]), [words(1)])
        self.request(11, [fd])
        self.assertEqual(self.request(8, [fd], [4]), [words(0)])
        self.request(3, [fd])
