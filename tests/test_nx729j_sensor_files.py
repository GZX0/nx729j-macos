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
        a.rpc_begin.argtypes = a.nx_mount.argtypes + [c.c_void_p]+[c.c_uint32]*6
        a.rpc_end.argtypes = []
        a.rpc_end.restype = None
        a.rpc_tx.argtypes = [c.c_uint64, c.c_void_p]
        a.rpc_sent.argtypes = [c.c_uint64]
        a.rpc_extend.argtypes = [c.c_uint64, c.c_uint32, c.c_uint32]
        a.rpc_pending.argtypes = []
        a.rpc_cancel.argtypes = []
        a.rpc_rx.argtypes = [c.c_uint64, c.c_void_p, c.c_size_t]
        a.rpc_poll.argtypes = [c.c_uint64]
        a.rpc_uncertain.argtypes = []
        a.rpc_change.argtypes = [c.c_uint32]
        a.rpc_change.restype = None
        cls.packs = {}
        if IMAGE.is_file():
            with IMAGE.open("rb") as f:
                cls.raw = VENDOR["Vendor"](VENDOR["Sparse"](f)).sensors()
            cls.packs = VENDOR["sensor_packs"](cls.raw)

    def setUp(self):
        self.heap = c.create_string_buffer(BASE*4)
        self.id = Board(19, 519, 0x20000, 8, 0x10000, 0)
        self.addCleanup(self.api.nx_close)
        self.addCleanup(self.api.rpc_end)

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

    # Host loop for the vendor attach, listener startup and next2 handoff.
    DENY, READY, SENT, WAIT, OTHER, EARLY, DONE, STOP, WINDOW = range(9)

    def begin(self, group=0, soc=519, slot=70, start=17, end=500, addr=0x60000000, fault=0, ok=True):
        if not self.packs:
            self.skipTest("local A17 image required")
        self.api.rpc_end()
        self.buf = c.create_string_buffer(self.packs[soc])
        self.id[1] = soc
        got = self.api.rpc_begin(self.id, self.buf, len(self.buf)-1, digest, self.heap, group,
                                 addr, slot, start, end, fault)
        self.assertEqual(got, ok)
        self.tag = addr | ((group+3)<<32)
        self.slot, self.seq = slot, start

    def frame(self, handle, sc, send=True):
        msg = c.create_string_buffer(40)
        self.assertEqual(self.api.rpc_tx(20, msg), self.READY)
        copy = msg.raw
        self.assertEqual(self.api.rpc_tx(20, msg), self.READY)
        self.assertEqual(msg.raw, copy)
        ctx = self.seq<<16 | self.slot<<6 | 2
        self.seq += 1
        self.assertEqual(struct.unpack("<iiQIIQQ", msg.raw),
                         (0 if handle == 1 else 501, 502, ctx, handle, sc, self.tag, 4096))
        self.assertEqual(self.api.rpc_sent(ctx ^ 4), self.DENY)
        if send:
            self.assertEqual(self.api.rpc_sent(ctx), self.SENT)
            self.assertEqual(self.api.rpc_sent(ctx), self.DENY)
            self.assertEqual(self.api.rpc_tx(20, msg), self.WAIT)
            self.assertEqual(msg.raw, bytes(40))
        return ctx

    def args(self, slots):
        n = len(slots)
        for i, (offset, size) in enumerate(slots):
            desc = struct.unpack_from("<QQ", self.heap, 16*i)
            self.assertEqual(desc, (self.tag+offset if size else 0, size))
            self.assertEqual(struct.unpack_from("<II", self.heap, 16*n+8*i), (int(size>0), i))
            addr = self.tag + (offset & -4096) if size else 0
            pages = ((offset % 4096) + size + 4095) & -4096 if size else 0
            self.assertEqual(struct.unpack_from("<QQ", self.heap, 24*n+16*i), (addr, pages))
        self.assertEqual(self.heap[40*n:40*n+484], bytes(484))

    def rx(self, ctx, flag=0, status=0, ver=2, want=DONE, count=24, now=20):
        data = struct.pack("<QiIII", ctx, status, flag, 25, ver)
        self.assertEqual(self.api.rpc_rx(now, data.ljust(count, b"\0"), count), want)

    def setup_listener(self):
        ctx = self.frame(1, 0x10000, send=False)
        self.args([(640, 4)])
        self.assertEqual(self.heap[640:644], words(501))
        self.rx(ctx, want=self.OTHER)
        self.assertEqual(self.api.rpc_sent(ctx), self.SENT)
        self.rx(ctx, count=16)
        nxt = self.frame(3, 0x3000000)
        self.rx(ctx, want=self.OTHER)
        self.rx(nxt, flag=1, want=self.EARLY)
        self.rx(nxt, flag=2, want=self.EARLY)
        self.assertEqual(self.api.rpc_poll(20), self.WAIT)
        self.rx(nxt, flag=3)
        op = self.frame(0, 0x20200)
        name = b"adsp_default_listener\0"
        self.args([(768,8), (896,len(name)), (1024,8), (1152,64)])
        self.assertEqual(self.heap[768:776], words(len(name),64))
        self.assertEqual(self.heap[896:896+len(name)], name)
        self.heap[1024:1032] = words(0x321,0)
        self.rx(op)
        reg = self.frame(0x321, 0)
        self.rx(reg)

    def reverse(self, ctx, tag, mid, inputs, sizes, handle=16):
        request = sections(inputs)+words(*sizes)
        sc = (mid<<24) | (len(inputs)<<16) | (len(sizes)<<8)
        self.heap[896:912] = words(tag, handle, sc, len(request))
        self.heap[BASE*2:BASE*2+len(request)] = request
        self.rx(ctx, flag=2, want=self.EARLY)
        self.rx(ctx)
        nxt = self.frame(3, 0x4020200)
        old, rc, n, cap = struct.unpack_from("<IiII", self.heap, 768)
        self.assertEqual((old,cap), (tag,65536))
        self.args([(768,16), (65536,n), (896,16), (131072,65536)])
        self.assertEqual(self.heap[BASE+n:BASE*2], bytes(BASE-n))
        self.assertEqual(self.heap[BASE*2:BASE*3], bytes(BASE))
        return nxt, rc, self.heap[BASE:BASE+n]

    def test_mapped_session(self):
        for i in range(5):
            self.begin(group=i, soc=536 if i%2 else 519, slot=1023-i,
                       addr=0xf7fc0000 if i==4 else 0x60000000+4096*i)
            self.setup_listener()
            nxt = self.frame(3, 0x4020200)
            self.assertEqual(self.heap[768:784], words(0,0xffffffff,0,65536))
            self.args([(768,16), (0,0), (896,16), (131072,65536)])
            nxt, rc, prev = self.reverse(nxt, 77, 0, [words(0), b"apps_std\0"], [8, 8], handle=0)
            self.assertEqual((rc,prev), (0,sections([words(16,0),bytes(8)])))
            nxt, rc, prev = self.reverse(nxt, 78, 0, [words(0), CONF+b"\0", b"rb\0"], [4])
            self.assertEqual((rc,prev), (0,sections([words(1)])))
            nxt, rc, prev = self.reverse(nxt, 79, 4, [words(1,1024)], [8,1024])
            data = self.raw["sns_reg_config"]
            self.assertEqual(rc,0)
            self.assertTrue(prev == sections([words(len(data),1),data.ljust(1024,b"\0")]))
            nxt, rc, prev = self.reverse(nxt, 80, 3, [words(1)], [])
            self.assertEqual((rc,prev), (0,b""))
            nxt, rc, prev = self.reverse(nxt, 81, 0, [words(0), PERSIST+b"\0", b"w\0"], [4])
            self.assertNotEqual(rc,0)
            self.assertEqual(prev,b"")
            self.assertTrue(self.packs[self.id[1]] == self.buf.raw[:-1])
            self.assertEqual(self.api.rpc_poll(1000), self.STOP)
            self.assertTrue(self.api.rpc_uncertain())

    def need_window(self, last=22):
        self.begin(end=last, start=last-5)
        self.setup_listener()
        self.assertEqual(self.api.rpc_pending(), 0)
        nxt = self.frame(3, 0x4020200)
        self.assertEqual(self.api.rpc_pending(), 1)
        self.assertEqual(self.api.rpc_extend(20, 25, 30), self.DENY)
        nxt, rc, prev = self.reverse(nxt, 61, 0, [words(0), CONF+b"\0", b"rb\0"], [4])
        self.assertEqual((rc,prev), (0,sections([words(1)])))
        self.assertEqual(self.api.rpc_pending(), 3)
        request = sections([words(1, 3)])+words(8,3)
        self.heap[896:912] = words(62, 16, 0x4010200, len(request))
        self.heap[BASE*2:BASE*2+len(request)] = request
        self.rx(nxt, want=self.WINDOW if last < 0xffffffff else self.STOP)
        self.assertEqual(self.api.rpc_pending(), 2)
        self.assertTrue(self.api.rpc_uncertain())
        return nxt

    def test_extend_without_repeating_file_read(self):
        self.begin(start=17, end=21, ok=False)  # no room for the first reply
        prev = self.need_window()
        expected = sections([words(3,0),self.raw["sns_reg_config"][:3]])
        self.assertEqual(self.heap[BASE:BASE+len(expected)], expected)
        before = self.heap.raw
        for first, last in ((22,25),(1,21),(24,23),(0,0)):
            self.assertEqual(self.api.rpc_extend(20, first, last), self.DENY)
            self.assertEqual(self.api.rpc_poll(20), self.WINDOW)
            msg = c.create_string_buffer(b"x"*40,40)
            self.assertEqual(self.api.rpc_tx(20,msg), self.WINDOW)
            self.assertEqual(msg.raw, bytes(40))
            self.rx(prev, want=self.OTHER)
            self.assertEqual(self.api.rpc_sent(prev), self.DENY)
            self.assertTrue(self.heap.raw == before)
        self.assertEqual(self.api.rpc_extend(20,70,99),self.READY)
        self.seq = 70
        ctx = self.frame(3,0x4020200)
        self.assertEqual(self.heap[768:784],words(62,0,len(expected),65536))
        self.assertEqual(self.heap[BASE:BASE+len(expected)],expected)
        self.rx(prev,want=self.OTHER)
        ctx, rc, prev = self.reverse(ctx, 63, 8, [words(1)], [4])
        self.assertEqual((rc,prev),(0,sections([words(3)])))
        self.rx(ctx,status=-5,want=self.STOP)
        self.assertEqual(self.api.rpc_pending(),2)
        self.assertEqual(self.api.rpc_cancel(), self.STOP)
        self.assertEqual(self.api.rpc_pending(),2)

    def test_pending_reply_and_late_submission(self):
        self.need_window(last=0xffffffff)
        self.assertEqual(self.api.rpc_extend(20,1,100),self.DENY)
        self.assertEqual(self.api.rpc_poll(20),self.DENY)
        for when in (19,1000):
            self.need_window()
            self.assertEqual(self.api.rpc_extend(when,23,50),self.STOP)
            self.assertEqual(self.api.rpc_pending(),2)
        for fault in range(1,27):
            self.need_window()
            self.api.rpc_change(fault)
            self.assertEqual(self.api.rpc_extend(20,23,50),self.STOP)
            self.assertEqual(self.api.rpc_pending(),2)
            self.begin()
            ctx = self.frame(1,0x10000,send=False)
            self.api.rpc_change(fault)
            self.assertEqual(self.api.rpc_sent(ctx),self.STOP)
            self.assertEqual(self.api.rpc_pending(),1)
            self.rx(ctx,want=self.DENY)

    def test_lost_ownership(self):
        for kwargs in (dict(group=5), dict(slot=1024), dict(addr=0x5ffff000), dict(addr=0x60000004),
                       dict(addr=0xf7fc1000), dict(start=0), dict(start=97,end=100), dict(end=0)):
            self.begin(**kwargs,ok=False)
        for fault in range(1,27):
            if fault>=7:
                self.begin(fault=fault,ok=False)
            self.begin()
            ctx = self.frame(1,0x10000)
            self.api.rpc_change(fault)
            self.rx(ctx,want=self.STOP)
            self.assertEqual(self.api.rpc_uncertain(),1)
            self.rx(ctx,want=self.DENY)
        self.begin()
        self.assertEqual(self.api.rpc_poll(9), self.STOP)
        self.assertFalse(self.api.rpc_uncertain())

    def test_response_lifetime(self):
        for kwargs in (dict(count=12), dict(count=20), dict(count=25), dict(ver=3),
                       dict(flag=4), dict(now=1000), dict(now=19), dict(status=-5)):
            self.begin()
            ctx = self.frame(1,0x10000)
            self.rx(ctx ^ 2,want=self.OTHER)
            self.rx(ctx,want=self.STOP,**kwargs)
            self.assertEqual(self.api.rpc_uncertain(), "status" not in kwargs)
        self.begin()
        ctx = self.frame(1,0x10000)
        for _ in range(4):
            self.rx(ctx,flag=1,want=self.EARLY)
        self.rx(ctx,flag=2,want=self.STOP)
        for handle, err in ((0,0), (1,0), (3,0), (0xffffffff,0), (45,1)):
            self.begin()
            self.rx(self.frame(1,0x10000))
            self.rx(self.frame(3,0x3000000))
            op = self.frame(0,0x20200)
            self.heap[1024:1032] = words(handle,err)
            self.rx(op,want=self.STOP)
        self.begin()
        self.setup_listener()
        self.rx(self.frame(3,0x4020200),want=self.STOP)
        self.assertEqual(self.api.rpc_pending(),2)  # no usable descriptor or deliverable answer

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
