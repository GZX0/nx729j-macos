"""Hub keyboard, mouse and receiver tests on a simulated USB2 transport."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get('CXX') or shutil.which('clang++') or shutil.which('g++') or shutil.which('zig')


@unittest.skipUnless(CXX, 'requires a C++17 compiler')
class HubHid(unittest.TestCase):
    def test_darwin_sink(self):
        zig = Path(CXX).stem == 'zig'
        if not zig and 'clang' not in Path(CXX).stem:
            self.skipTest('requires arm64 Darwin code generation')
        compiler = [CXX, 'cc', '-target', 'aarch64-macos'] if zig else [CXX, '-target', 'arm64-apple-macos']
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == 'nt' else None) as tmp:
            folder = Path(tmp)
            source = folder / 'bridge.cpp'
            source.write_text("""
#include "NxHubHid.h"
#include "NxUsbHid.h"
using Endpoint=nx_usb::xhci::hid::Endpoint;
struct Transport {
    bool live(uint64_t);
    bool control(unsigned,unsigned,unsigned,unsigned,unsigned,uint8_t *,unsigned);
    unsigned address(unsigned,unsigned,unsigned,unsigned,unsigned);
    bool packet(unsigned,unsigned);
    bool branch(unsigned,const nx_usb::xhci::HubConfig &);
    bool outlet(unsigned,unsigned,bool);
    bool translator(unsigned,const nx_usb::xhci::HubDetails &);
    bool configure(unsigned,const Endpoint *,unsigned,unsigned);
    int interrupt(unsigned,const Endpoint &,uint8_t *,unsigned);
    bool quarantined(unsigned);
    void close(unsigned,bool);
};
using Connection=nx_usb::xhci::hid::Session<Transport,nx_usb_hid::Sink>;
static_assert(sizeof(Connection)<=2560,"session storage");
template class nx_usb::xhci::hid::Session<Transport,nx_usb_hid::Sink>;
""", encoding='ascii')
            obj = folder / 'bridge.o'
            subprocess.run([*compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Oz',
                            '-fapple-kext', '-fno-exceptions', '-fno-rtti', '-ffreestanding', '-DKERNEL=1',
                            '-nostdinc++', '-I', ROOT / 'package', '-c', source, '-o', obj],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True, timeout=100)
            data = obj.read_bytes()
            self.assertEqual(data[:8], bytes.fromhex('cf fa ed fe 0c 00 00 01'))
            for name in (b'_nx_usb_hid_attach\0', b'_nx_usb_hid_report\0', b'_nx_usb_hid_detach\0'):
                self.assertIn(name, data, repr(name))
            self.assertNotIn(b'__mod_init_func', data)

    def test_session(self):
        compiler = [CXX, 'cc'] if Path(CXX).stem == 'zig' else [CXX]
        flags = ['-std=c++17', '-Wall', '-Wextra', '-Werror', '-UNDEBUG', '-fno-exceptions',
                 '-fno-rtti', '-nostdinc++', '-I', ROOT / 'package']
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == 'nt' else None) as tmp:
            folder = Path(tmp)
            exe = folder / ('hid.exe' if os.name == 'nt' else 'hid')
            subprocess.run([*compiler, *flags, ROOT / 'tests/nx729j_hub_hid.cpp', '-o', exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True, timeout=100)
            subprocess.run([exe], cwd=folder, check=True, timeout=15)


if __name__ == '__main__':
    unittest.main()
