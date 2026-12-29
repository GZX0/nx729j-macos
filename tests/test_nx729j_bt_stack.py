"""Exercise the board firmware adapter with the pinned QBT and Linux sources.

Requires QCA_BLUETOOTH_DIR with the prepared out/linux, and a local A17
NX729J_BT_IMAGE. No radio, firmware extraction, or kernel build.
"""
import ctypes as c
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
Q = Path(os.environ.get("QCA_BLUETOOTH_DIR", ROOT / "drivers/QcaBluetooth")).resolve()
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or CC
READ = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint64, c.c_void_p, c.c_size_t)
SHA = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_size_t, c.c_void_p)
INV = runpy.run_path(str(ROOT / "scripts/nx729j-wcn-inventory.py"))
READY = CC and CXX and os.environ.get("NX729J_BT_IMAGE") and (Q / "out/linux/btqca.c").is_file()


def compiler(tool):
    return [tool, "cc"] if Path(tool).stem == "zig" else [tool]


class BoardBuild(unittest.TestCase):
    def test_only_linux_command_caller_uses_gate(self):
        # Exercise the actual argument generator. No external command or
        # kernel SDK is used, including QBT's network preparation step.
        build = ROOT / "scripts/build-qca-bluetooth.py"
        launcher = (ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        self.assertIn("*(['--nx729j', KITS] if MACOS else [])",launcher)
        for nx in (True,False):
            with self.subTest(nx=nx),tempfile.TemporaryDirectory() as t:
                root = Path(t).resolve()
                out = root/"out"
                example = root/"build/sheng-source-storage/BootDiagExport.command.json"
                bsd = root/"build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_exec.o.json"
                example.parent.mkdir(parents=True)
                bsd.parent.mkdir(parents=True)
                example.write_text(json.dumps(["clang","-xc","dummy.c","-o","dummy.o"]))
                bsd.write_text(json.dumps({"directory":str(root)}))
                argv=[str(build),str(root),str(out),"--tree",str(root)]
                if nx: argv += ["--nx729j",str(ROOT/"package")]
                compiled={}

                def stub(cmd,**kwargs):
                    if cmd[0]=="clang":
                        src=Path(cmd[cmd.index("-xc")+1])
                        if src.name=="NxBtCommand.c":
                            self.assertEqual(src,ROOT/"package"/"NxBtCommand.c")
                        else:
                            self.assertIn(root,src.parents)
                            src.parent.mkdir(parents=True,exist_ok=True)
                            src.write_bytes(b"")
                        Path(cmd[cmd.index("-o")+1]).write_bytes(b"")
                        compiled[src.name]=cmd
                    else:
                        self.assertEqual(Path(cmd[1]),root/"tools/prepare-linux.py")
                    return subprocess.CompletedProcess(cmd,0,"","")

                env=dict(os.environ,UNIXNU_XNU_TARGET="macosx" if nx else "iphoneos")
                with patch.object(subprocess,"run",stub), patch.object(sys,"argv",argv), \
                     patch.object(os,"environ",env), \
                     contextlib.redirect_stdout(io.StringIO()):
                    runpy.run_path(str(build))
                self.assertIn("qbt_tty.c" if nx else "qbt_transport.c",compiled)
                self.assertEqual("NxBtCommand.c" in compiled,nx)
                self.assertEqual([name for name,cmd in compiled.items() if
                                  "-Dqbt_command=nx_bt_command" in cmd],["qbt_linux.c"] if nx else [])


@unittest.skipUnless(READY, "requires A17 image and prepared QcaBluetooth")
class Hamilton(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        lock = json.loads((Q / "tools/source-lock.json").read_text(encoding="utf-8"))
        if lock["commit"] != "1fb56e66091e71160d7c7f8e13b065d5b6ab8b8c":
            raise ValueError("review the pinned Linux source before using new QBT")
        for name in ("btqca.c", "btqca.h"):
            data = (Q / "out/linux" / name).read_bytes()
            if hashlib.sha256(data).hexdigest() != lock["files"]["drivers/bluetooth/"+name]:
                raise ValueError("local Linux file does not match QBT source-lock")
        folder = tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None)
        cls.addClassCleanup(folder.cleanup)
        temp = Path(folder.name)
        env = dict(os.environ, TMP=folder.name, TEMP=folder.name)
        src = (ROOT / "package/BluetoothProbe.cpp").read_text(encoding="utf-8")
        a = src.index("#if defined(NX729J_WCN) && NX729J_WCN", src.index("void release(void *"))
        cb = src[a:src.index("void log(void *",a)]
        clk = src[src.index("int clockVote("):src.index("int setRate(")]
        (temp/"Callbacks.inc").write_text("struct { bool clocked=true,gated=false; } bt;\n"+clk+cb,
                                          encoding="utf-8")
        flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-DNX729J_WCN=1", "-I", str(temp),
                 "-I", str(ROOT / "package")]
        if os.name!="nt":
            flags += ["-fPIC"]
        for sub in ("include","src","shim","out/linux"):
            flags += ["-I", str(Q/sub)]
        paths = [Q/"src/qbt_core.c", Q/"src/qbt_linux.c", Q/"out/linux/btqca.c",
                 ROOT/"package/FatVolume.c", ROOT/"package/NxBtFirmware.c", ROOT/"package/NxBtCommand.c",
                 ROOT/"tests/nx729j_bt_stack.cpp"]
        objs = []
        for p in paths:
            dest = temp/(p.stem+".o")
            opts = (["-std=c++17","-fno-exceptions","-fno-rtti","-nostdinc++"] if p.suffix==".cpp"
                    else ["-std=c11"])
            if Q in p.parents:
                opts += ["-Wno-sign-compare","-Wno-unused-parameter"]
            if p==Q/"src/qbt_linux.c":
                opts += ["-Dqbt_command=nx_bt_command"]
            subprocess.run([*compiler(CXX if p.suffix==".cpp" else CC),*flags,*opts,
                            "-c",p,"-o",dest],env=env,cwd=temp,check=True)
            objs.append(dest)
        lib = temp/("hamilton.dll" if os.name=="nt" else "hamilton.so")
        link = ["-dynamiclib"] if sys.platform=="darwin" else ["-shared"]
        if os.name=="nt":
            link += ["-Wl,--export-all-symbols"]
        subprocess.run([*compiler(CC),*objs,*link,"-o",lib],env=env,cwd=temp,check=True)
        cls.api = c.CDLL(str(lib))
        if os.name=="nt":
            import _ctypes
            cls.addClassCleanup(_ctypes.FreeLibrary,cls.api._handle)
        cls.api.nx_stack.argtypes = [READ,c.c_uint64,SHA,c.c_uint,c.c_uint,c.c_uint,c.POINTER(c.c_uint)]
        image = Path(os.environ["NX729J_BT_IMAGE"])
        if image.stat().st_size>128<<20:
            raise ValueError("unexpected image size")
        cls.raw=image.read_bytes()
        sectors = struct.unpack_from("<H",cls.raw,19)[0] or struct.unpack_from("<I",cls.raw,32)[0]
        cls.size=sectors*struct.unpack_from("<H",cls.raw,11)[0]
        manifest = INV["inventory"](str(image), ("image",), INV["BT"])
        cls.ids=sorted({int(alias.split(".b")[1],16) for row in manifest["hmtnv20"]["groups"]
                        for alias in row["aliases"] if not alias.endswith(".bin")})

    def start(self,board=0x14,fault=0,mtu=31,bad_hash=0):
        digests = 0
        @READ
        def read(_, offset, out, size):
            if offset+size>len(self.raw):
                return -1
            c.memmove(out,self.raw[offset:offset+size],size)
            return 0

        @SHA
        def digest(data, size, out):
            nonlocal digests
            digests += 1
            if digests==bad_hash:
                return -1
            c.memmove(out,hashlib.sha256(c.string_at(data,size)).digest(),32)
            return 0

        results = (c.c_uint*11)()
        rc=self.api.nx_stack(read,self.size,digest,board,fault,mtu,results)
        self.assertEqual(results[10],0, f"controller assertion at line {results[10]} with rc {rc}")
        return rc, list(results), digests

    def test_boards(self):
        self.assertEqual(len(self.ids),45)
        for board in self.ids:
            with self.subTest(board=board):
                rc,r,n=self.start(board)
                self.assertEqual((rc,n),(0,2))
                self.assertEqual(r[0],2)
                self.assertGreater(r[1],900)
                self.assertGreater(r[2],30)
                self.assertEqual(r[3:9],[1,1,1,1,3200000,1])
                self.assertGreater(r[9],0)

    def test_fragments(self):
        for mtu in (1,2,3,4,5,6,7,10,11,17,20,21,22,243,245,249,259):
            with self.subTest(mtu=mtu):
                self.assertEqual(self.start(mtu=mtu)[0],0)

    def test_failure_boundaries(self):
        before_patch = (1,2,8,11,12,13,14)
        before_nvm = (3,5,6,9,10,15)
        for fault in range(1,16):
            with self.subTest(fault=fault):
                rc,r,n=self.start(fault=fault)
                self.assertLess(rc,0)
                self.assertFalse(r[6])
                if fault in before_patch:
                    self.assertEqual(r[7],115200)
                self.assertEqual(n,0 if fault in before_patch else 1 if fault in before_nvm else 2)
        for bid in (0,0xffff,0x7fff):
            rc,r,n=self.start(board=bid)
            self.assertLess(rc,0)
            self.assertEqual((n,r[0],r[3:7]),(1,1,[1,1,0,0]))
        for which in (1,2):
            rc,r,n=self.start(bad_hash=which)
            self.assertLess(rc,0)
            self.assertEqual((n,r[0],r[5],r[6]),(which,which-1,0,0))
