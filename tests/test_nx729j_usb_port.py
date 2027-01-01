"""Build the Port adapter with fake IOKit maps and PMIC observer."""
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
SOURCE = os.environ.get("NX729J_ACM_SOURCE")

IOKIT = """#pragma once
#include <stdint.h>
using IOOptionBits = uint32_t;
enum { kIOMapAnywhere=1, kIOMapInhibitCache=2, kIOMapReadOnly=4 };
struct IOMemoryMap {
    unsigned i;
    uint64_t getLength();
    uintptr_t getVirtualAddress();
    void release();
};
struct IODeviceMemory {
    unsigned i;
    static IODeviceMemory *withRange(uint64_t pa, unsigned bytes);
    IOMemoryMap *map(IOOptionBits mode);
    void release();
};
void IODelay(unsigned us);
uint64_t mach_absolute_time();
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *out);
"""

# Compile the real startup translation unit, including its ARM cache
# maintenance instructions. Only platform declarations are supplied here.
START_HEADERS = {
    "IOKit/IOLib.h": IOKIT + """
#include <stddef.h>
using IOByteCount = uint64_t;
using vm_offset_t = uintptr_t;
enum { kIODirectionInOut=3, kIOMemoryPhysicallyContiguous=16, kIOMemoryMapperNone=32,
       kIOReturnSuccess=0, PAGE_SIZE=16384, PAGE_SHIFT=14 };
extern "C" void bzero(void *, size_t);
""",
    "IOKit/IOBufferMemoryDescriptor.h": """
struct IOBufferMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *, IOOptionBits, IOByteCount, IOByteCount);
    IOByteCount getLength();
    int prepare();
    void *getBytesNoCopy();
    uint64_t getPhysicalSegment(IOByteCount, IOByteCount *, IOOptionBits);
};
""",
    "IOKit/IODeviceMemory.h": "",
    "IOKit/IOMemoryDescriptor.h": "",
    "IOKit/IOLocks.h": """
struct IOLock;
IOLock *IOLockAlloc();
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *, void *, bool);
int IOLockSleepDeadline(IOLock *, void *, uint64_t, int);
""",
    "kern/task.h": "extern void *kernel_task;",
    "vm/memory_types.h": "#define VM_WIMG_DEFAULT 0\n",
    "kern/thread.h": """
#pragma once
using thread_t = struct thread *;
using wait_result_t = int;
enum { KERN_SUCCESS=0, THREAD_UNINT=0 };
thread_t current_thread();
void thread_set_thread_name(thread_t, const char *);
void thread_terminate(thread_t);
void thread_deallocate(thread_t);
int kernel_thread_start(void (*)(void *,wait_result_t), void *, thread_t *);
""",
    "kern/clock.h": """
#pragma once
constexpr unsigned kMillisecondScale = 1000000;
void clock_interval_to_deadline(uint32_t, uint32_t, uint64_t *);
""",
    "pexpert/pexpert.h": "bool PE_parse_boot_argn(const char *, void *, int);",
    "sys/errno.h": "enum { EIO=5, ENXIO=6, ENOMEM=12, EACCES=13, EBUSY=16, EINVAL=22 };",
}


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class UsbPort(unittest.TestCase):
    def build(self, gadget):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            if gadget:
                runpy.run_path(str(ROOT / "scripts/nx729j-acm.py"))["prepare"](Path(SOURCE), folder / "src")
            for h in ("IOKit/IOLib.h", "IOKit/IOMemoryDescriptor.h", "IOKit/IODeviceMemory.h", "kern/clock.h"):
                dest = folder / h
                dest.parent.mkdir(exist_ok=True)
                dest.write_text(IOKIT if h == "IOKit/IOLib.h" else "", encoding="utf-8")
            if gadget:
                for name in ("IOKit/IOLocks.h", "kern/thread.h", "kern/clock.h"):
                    (folder / name).write_text(START_HEADERS[name], encoding="utf-8")
            (folder / "lock.cpp").write_text(
                '#include "NxUsbObserver.h"\n'
                'uint32_t nx_usb::ObserverGuard::state = 0;\n'
                'bool otherObserver() { nx_usb::ObserverGuard g; return g.ready(); }\n', encoding="utf-8")
            exe = folder / ("port.exe" if os.name == "nt" else "port")
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package",
                     "-I", folder, "-I", folder / "src", f"-DWITH_GADGET={int(gadget)}"]
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_usb_port.cpp", "lock.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=15)

    def test_port(self):
        self.build(False)

    @unittest.skipUnless(SOURCE, "set NX729J_ACM_SOURCE for the reviewed Dwc3Gadget.h")
    def test_gadget(self):
        self.build(True)

    @unittest.skipUnless(SOURCE, "set NX729J_ACM_SOURCE for the reviewed Dwc3Gadget.h")
    def test_arm64_start(self):
        zig = Path(CXX).stem == "zig"
        if not zig and "clang" not in Path(CXX).stem:
            self.skipTest("requires clang or zig for Apple ARM64 code generation")
        compiler = [CXX, "cc", "-target", "aarch64-macos"] if zig else [CXX, "-target", "arm64-apple-macos"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            runpy.run_path(str(ROOT / "scripts/nx729j-acm.py"))["prepare"](Path(SOURCE), folder / "src")
            for name, code in START_HEADERS.items():
                header = folder / name
                header.parent.mkdir(exist_ok=True)
                header.write_text(code, encoding="utf-8")
            obj = folder / "NxUsbStart.o"
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Oz", "-fapple-kext",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-ffreestanding",
                            "-I", folder, "-I", folder / "src", "-I", ROOT / "package",
                            "-c", ROOT / "package/NxUsbStart.cpp", "-o", obj],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            # Mach-O 64-bit little-endian magic and CPU_TYPE_ARM64.
            data = obj.read_bytes()
            self.assertEqual(data[:8], bytes.fromhex("cf fa ed fe 0c 00 00 01"))
            for literal in (b"NX729JNCM\0", b"_nx_ncm_available\0", b"_nx_ncm_attach\0",
                            b"_nx_pc_network_ready\0", b"_nx_pc_run\0"):
                self.assertIn(literal, data, literal)
            # The PMIC guard must be an undefined external reference,
            # resolved once by WifiProbe, even under kernel linkage.
            pos = 32
            for _ in range(struct.unpack_from("<I", data, 16)[0]):
                cmd, size = struct.unpack_from("<II", data, pos)
                if cmd == 2:  # LC_SYMTAB
                    sym, n, strings = struct.unpack_from("<III", data, pos + 8)
                    kinds = []
                    for off in range(sym, sym + 16*n, 16):
                        key, kind = struct.unpack_from("<IB", data, off)
                        if data.startswith(b"__ZN6nx_usb13ObserverGuard5stateE\0", strings + key):
                            kinds.append(kind)
                    self.assertEqual(kinds, [1])
                    break
                pos += size
            else:
                self.fail("missing Mach-O symbol table")


if __name__ == "__main__":
    unittest.main()
