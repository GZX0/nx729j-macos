"""Check the real native host adapter with the pinned ABI and a work-loop fixture."""
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
KIT = ROOT / "package"
BUILD = runpy.run_path(str(ROOT / "scripts/build-sheng-uvc.py"))
FIX = json.loads((ROOT / "scripts/usb-uvc-26C5035r.json").read_text())
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


def emit(folder, arm):
    # The Darwin build uses the actual emitted family definitions. The
    # executable fixture implements only inherited methods that are used.
    decls = dict.fromkeys(BUILD["_HC_IOSVC_DECLS"] + BUILD["_PORT_IOSVC_DECLS"])
    virtuals = []
    overrides = {"getWorkLoop": "return gate;", "init": "return true;", "attach": "return true;",
                 "start": "return true;", "terminate": "return true;"}
    for d in decls:
        if d.startswith("void free("):
            continue
        s = d.replace(" override;", "")
        if arm:
            virtuals.append("virtual " + s + ";")
        else:
            name = s.split("(")[0].split()[-1].lstrip("*")
            ret = overrides.get(name, "" if s.startswith("void ") else "return {};")
            virtuals.append("virtual " + s + " {" + ret + "}")
    core = (ROOT / "tests/nx729j_native_kit.h").read_text().replace(
        "/* SERVICES */", "\n    ".join(virtuals))
    if not arm:
        core = core.replace("int snprintf(char *,size_t,const char *,...);", "")
    (folder / "NativeKit.h").write_text(core)
    for line in (KIT / "NxNativeController.cpp").read_text().splitlines():
        if line.startswith("#include <"):
            h = folder / line.split("<")[1].rstrip(">")
            h.parent.mkdir(exist_ok=True, parents=True)
            h.write_text('#include "NativeKit.h"\n')
    (folder / "IOKit/IOService.h").write_text('#include "NativeKit.h"\n')
    h = folder / "OriginalUsbUvcABI.h"
    BUILD["emit_uvc_abi_header"](FIX, h)
    if arm:
        return
    source = ['#pragma once', '#include "NativeKit.h"',
              'IOService *mock_device(uint32_t, uint16_t, uint32_t);',
              'IOService *mock_port(uint32_t);']
    for key in ("controller", "port"):
        base = FIX[key]
        source.extend(["class "+base["class"]+" : public IOService {", "public:"])
        for idx, name in base["macros"].items():
            m = base["methods"][idx]
            sig = ("virtual "+m["returns"]+" "+name+"("+m["parameters"]+")"+
                   (" const" if m.get("const") else ""))
            if int(idx) in base["pure_slots"]:
                source.append(sig+"=0;")
            elif name == "HC_CREATE_IOUSB_DEVICE":
                source.append("virtual IOService *HC_CREATE_IOUSB_DEVICE(uint32_t a,uint16_t b,uint32_t c)"
                              "{return mock_device(a,b,c);}")
            elif name == "PORT_CREATE_DEVICE":
                source.append("virtual IOService *PORT_CREATE_DEVICE(uint32_t a){return mock_port(a);}")
            else:
                source.append(sig+(" {}" if m["returns"]=="void" else " {return {};}"))
        source.append("};")
    helpers = h.read_text().split('extern "C" {', 1)[1]
    import re
    helpers = re.sub(r'\s*__asm__\("[^"]+"\)', '', helpers)
    h.write_text("\n".join(source)+'\nextern "C" {\n'+helpers)


@unittest.skipUnless(CXX, "requires C++17")
class NativeKit(unittest.TestCase):
    def exercise(self, arm):
        zig = Path(CXX).stem == "zig"
        cc = [CXX, "cc"] if zig else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder=Path(tmp)
            env=dict(os.environ, TMP=tmp, TEMP=tmp)
            emit(folder, arm)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                     "-nostdinc++", "-UNDEBUG", "-I", folder, "-I", KIT]
            if arm:
                if not zig and "clang" not in Path(CXX).stem:
                    self.skipTest("requires clang or zig for Apple ARM64")
                target = "aarch64-macos" if zig else "arm64-apple-macos"
                obj = folder / "controller.o"
                subprocess.run([*cc, "-target", target, *flags, "-Oz", "-Wno-unused-private-field",
                                "-fapple-kext", "-ffreestanding", "-DKERNEL=1", "-c",
                                KIT / "NxNativeController.cpp", "-o", obj], env=env, cwd=tmp, check=True)
                data = obj.read_bytes()
                self.assertEqual(data[:8], bytes.fromhex("cf fa ed fe 0c 00 00 01"))
                for key in ("_nx_native_open", "_nx_native_text", "_nx_native_end",
                            "_nx_native_drained", "_nx_native_reopen",
                            "__ZTV18NxNativeController", "__ZTV12NxNativePort",
                            "__GLOBAL__sub_I_NxNativeController.cpp", *FIX["helpers"].keys()):
                    if "getEndpointDescriptor" in key:
                        continue
                    self.assertIn(key.encode()+b"\0", data, key)
                for token in (b"ShengVirtualUvc", b"qcom_camera", b"AppleUSBXHCI", b"NxUsbBootHid",
                              b"native_ufs", b"_nx_qmp"):
                    self.assertNotIn(token, data, token)
            else:
                exe = folder/("native.exe" if os.name=="nt" else "native")
                subprocess.run([*cc, *flags, "-O1", "-Wno-unused-parameter",
                                ROOT / "tests/nx729j_native_kit.cpp", "-o", exe],
                               env=env, cwd=tmp, check=True, timeout=100)
                subprocess.run([exe], env=env, cwd=tmp, check=True, timeout=15)

    def test_qualified_calls(self):
        # Mock only the Mach-O reader. All method names, slots and original
        # addresses here are taken from the pinned family descriptions.
        calls=[]
        for key in ("controller","port"):
            cls=FIX[key]
            for i,name in cls["ioservice_overrides"]:
                if i==22 or (key=="controller" and i in (190,191)):
                    calls.append((name,int(cls["slots"][i][0],16)))
        self.assertEqual(len(calls),4)
        def symbols(_):
            return [(name,0,1) for name,_ in calls]
        def vtable(raw,found,vt,n):
            kind="port" if "Port" in vt else "controller"
            owner="12NxNativePort" if kind=="port" else "18NxNativeController"
            return [("__ZN"+owner+"6methodEv",(1<<63)|(1<<48)|(int(d,16)<<32))
                    for va,d in FIX[kind]["slots"]]
        def require(ok,why):
            self.assertTrue(ok,why)
        bound,_=BUILD["verify_uvc_object"](FIX,Path(__file__),0x4000,symbols,vtable,
                    lambda name:self.fail(name),require,("NxNativeController","NxNativePort"))
        for name,va in calls:
            self.assertEqual(bound[name],va+0x4000)

    def test_optional_camera(self):
        # The real builder must verify every linked subclass, resolve one
        # set of helpers and late-load the physical port independently.
        for camera in (None, ROOT/"drivers/QcomCamera"):
            with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as temp:
                compiled=[]; examined=[]; commands=[]
                def require(ok,reason):
                    self.assertTrue(ok,reason)
                def compile_cpp(src,obj,flags):
                    self.assertTrue(src.exists())
                    self.assertTrue((obj.parent/"OriginalUsbUvcABI.h").is_file())
                    self.assertIn("-Oz",flags)
                    compiled.append(src.stem)
                def verify(*args):
                    examined.append(args[-1])
                    return {"_common":0x40,"_"+args[-1][0]:0x50},set()
                build=BUILD["build_host_family"]
                with patch.dict(build.__globals__,verify_uvc_object=verify), patch.object(
                        subprocess,"run",lambda cmd,check:commands.append(list(map(str,cmd)))):
                    names=build(ROOT,Path(temp),camera,FIX["kernelcache_sha256"],compile_cpp,
                                "arm64e",Path(temp),Path(temp),0,None,None,None,require)
                expected=["NxNativeController"]+(["ShengVirtualUvc"] if camera else [])
                self.assertEqual(compiled,expected)
                self.assertEqual(examined,[("NxNativeController","NxNativePort")]+(
                    [("ShengVirtualUvcController","ShengVirtualUvcPort")] if camera else []))
                self.assertEqual([v.name for v in names],
                    [v+".late.o" for v in expected]+["uvc-bindings.o","uvc-addresses.o"])
                asm=(names[0].parent/"uvc-bindings.S").read_text()
                self.assertEqual(asm.count("_common:"),1)
                for i,s in enumerate(expected):
                    self.assertIn("--remove-section=__DATA,__mod_init_func",commands[i])
                    self.assertIn("--globalize-symbol=__GLOBAL__sub_I_"+s+".cpp",commands[i])

    def test_arm64_adapter(self):
        self.exercise(True)

    def test_physical_kit(self):
        self.exercise(False)


if __name__ == "__main__":
    unittest.main()
