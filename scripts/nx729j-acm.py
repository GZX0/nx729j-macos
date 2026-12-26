#!/usr/bin/env python3
"""Prepare the portable CDC ACM core from an unmodified OnePlus source directory.

No hardware setup or changes to the shared checkout. The
caller supplies drivers/soc/usb/Sm8750Dwc3 at REV. Preserve its licence and
provenance with every copy. Only the generic USB core is used, not the SoC
driver, user shell, HID monitor, power management or SMMU implementation.
"""
import argparse
import hashlib
from pathlib import Path


REV = "99d7077fe9ae0889d7c428395dc91a27b5b6fb83"
FILES = {
    "Dwc3Gadget.h": "e292e83a75ff5d00a33ad44351052f6c29edc70428ec4aa1c249dd08e05213ae",
    "Dwc3Regs.h": "21d064dda8840d23486a12754bb12fa33b35e754b17b9a2c817e7ad9f38377d2",
    "UsbDescriptors.h": "87383af535a2d1c2f1fea1df7c4edeed413939f4961ba46325798298d27e1cbf",
    "Ncm.h": "c3049eb153a0b8fed4a226b7620b17b17dc0f92d66c46723c4eedb0775e3c4a9",
    "TxFifoPlan.h": "ba85a5fbe39ca88cba39c095c1e5532946ca2945d1041e0221e18c1ce3c01bee",
    "LICENSE": "c3b5bc2960852a3a6e3c7cae1f52486e21fd6115e925a3353e10214792ce88fb",
    "UPSTREAM": "f0302e1682dd7aa35c982694076470cc1f007df82c44d76953a8bf8e169d2a76",
}


def prepare(source, output):
    source = source.resolve(strict=True)
    files = {}
    for name, digest in FILES.items():
        data = (source / name).read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"unreviewed {name}, expected Sm8750Dwc3 at {REV}")
        files[name] = data

    def change(name, old, new):
        if files[name].count(old) != 1:
            raise ValueError(f"unexpected {name} anchor")
        files[name] = files[name].replace(old, new)

    # pid.codes private test ID. This fixed identifier contains no device ID.
    desc = "UsbDescriptors.h"
    change(desc, b'"erhai macOS debug", "ERHAIDBG", "erhai kernel console"',
           b'"NX729J USB serial", "NX729JACM", "NX729J ACM"')
    change(desc, b"kStringCountAcm = 7", b"kStringCountAcm = 5")
    core = "Dwc3Gadget.h"
    change(core, b"    portCount = ports < 1 ? 1 : ports > kPorts ? kPorts : ports;",
           b"    (void)ports; portCount = 1;")
    change(core, b"    netOn = net;", b"    (void)net; netOn = false;")
    change(core, b"      if (index >= 2 * portCount) return stall;",
           b"      if (!configured() || index != 0) return stall;")
    # A new DTR session must never inherit TRBs from a preceding connection.
    # SET_CONFIGURATION(0) also closes the port, even without a DTR change.
    change(core, b"      lineState[pendLinePort] = pendLineValue;", b"""\
      if ((lineState[pendLinePort] & 1u) && !(pendLineValue & 1u)) {
        endXfer(physOf(bulkEp(0), false));
        endXfer(physOf(bulkEp(0), true));
      }
      lineState[pendLinePort] = pendLineValue;""")
    change(core, b"  void unconfigure()\n  {", b"""\
  void unconfigure()
  {
    lineState[0] = 0;
    h->lineState(0, 0);""")
    change(core, b"    cmd(phys, CMD_ENDTRANSFER | DEPCMD_FORCERM | depcmdParam(ep[phys].resource), 0, 0, 0, nullptr);",
           b"""\
    if (!cmd(phys, CMD_ENDTRANSFER | DEPCMD_FORCERM | depcmdParam(ep[phys].resource), 0, 0, 0, nullptr))
      markWedged("ACM transfer did not stop", phys);""")
    # One takeover per boot. A host stall, physical disconnect, role
    # change or malformed event must not trigger DCTL or QSCRATCH writes
    # to resurrect a session. DTR changes remain valid on the same cable.
    change(core, b"    followPort();", b"    // NX729J keeps the firmware role.")
    change(core, b"      reconnect();", b'      markWedged("ACM enumeration timeout", 0);')
    change(core, b'      snapshot("no request for 10 s and not configured: soft disconnect, connect again");',
           b'      snapshot("no request for 10 s and not configured");')
    change(core, b"      busReset(false);\n      break;",
           b'      markWedged("ACM disconnect", 0);\n      break;')
    change(core, b"      stats.speed = uint8_t(speed);", b"""\
      if (speed != SPEED_HS && speed != SPEED_FS_30_60 && speed != SPEED_FS_48) {
        markWedged("ACM unexpected speed", speed);
        return;
      }
      stats.speed = uint8_t(speed);""")
    # A second read in poll() can observe more events than the outer
    # guard. Leave a malformed count for a controlled shutdown. Discard
    # the remainder of a terminal batch without processing later SETUPs.
    change(core, b"""\
      count = count > Layout::kEventBytes ? Layout::kEventBytes : count & ~3u;
      if (!count) return 0;""", b"""\
      markWedged("ACM invalid event count", count);
      return 0;""")
    change(core, b"      handle(e);", b"""\
      handle(e);
      if (wedged_ || stats.erratic || stats.overflows || stats.cmdErrors || stats.startErrors) break;""")
    output.mkdir(exist_ok=False)
    for name, data in files.items():
        (output / name).write_bytes(data)


def build_headers(output, local=None):
    """Kernel builder only. A local pin skips network access entirely."""
    from tempfile import TemporaryDirectory
    from urllib.request import urlopen
    root = ("https://raw.githubusercontent.com/yzddmr6/onepluspad-2pro-macos/"
            + REV + "/drivers/soc/usb/Sm8750Dwc3/")
    with TemporaryDirectory(dir=output.parent) as folder:
        source = Path(local) if local else Path(folder) / "upstream"
        if not local:
            source.mkdir()
            for name in FILES:
                with urlopen(root + name, timeout=30) as response:
                    raw = response.read(256 * 1024 + 1)
                if len(raw) > 256 * 1024:
                    raise ValueError("oversized USB source")
                (source / name).write_bytes(raw)
        stage = Path(folder) / "ACM"
        prepare(source, stage)
        output.mkdir(exist_ok=True)
        if output.is_symlink() or any(p.name not in FILES or p.is_symlink() for p in output.iterdir()):
            raise ValueError("unexpected USB build directory")
        for name in FILES:
            (stage / name).replace(output / name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    prepare(args.source, args.output)
