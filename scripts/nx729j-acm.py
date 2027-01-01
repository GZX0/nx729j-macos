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
    # NCM is a second, explicitly requested personality, never a combined
    # function. Use precisely the endpoint numbers audited for ACM. No
    # additional FIFO, endpoint register aperture or DMA window.
    change(desc, b'"erhai user pipe",\n                                    "erhai input", "erhai network", "025049414E03"',
           b'"024E58729A02"')
    change(desc, b"kStrNet = 7, kStrNetMac = 8", b"kStrNet = 4, kStrNetMac = 5")
    change(desc, b"const char *s = kStrings[index];", b"""\
const char *s = kStrings[index];
  if (count == kStringCount) {
    if (index == 2) s = "NX729J USB Ethernet";
    if (index == 3) s = "NX729JNCM";
    if (index == 4) s = "NX729J NCM";
  }""")
    change(desc, b"0x50, 0x49, 0x41, 0x4e, 0x02", b"0x4e, 0x58, 0x72, 0x9a, 0x01")
    change(desc, b"0x50, 0x49, 0x41, 0x4e, 0x03", b"0x4e, 0x58, 0x72, 0x9a, 0x02")
    change(desc, b"kNetNotifyEp = notifyEp(kNetSlot), kNetBulkEp = bulkEp(kNetSlot)",
           b"kNetNotifyEp = notifyEp(0), kNetBulkEp = bulkEp(0)")
    change(desc, b"  const uint16_t mps = highSpeed ? 512 : 64;",
           b"  if (ports != (net ? 0u : 1u)) return 0;\n  const uint16_t mps = highSpeed ? 512 : 64;")
    change(core, b"    portCount = ports < 1 ? 1 : ports > kPorts ? kPorts : ports;",
           b"    portCount = (net && ports == 0) ? 0 : 1;")
    change(core, b"    netOn = net;", b"    netOn = (net && portCount == 0);")
    change(core, b"if (phys >= kNetNotifyPhys) endXfer(phys);",
           b"if (netOn && phys >= kNetNotifyPhys) endXfer(phys);")
    change(core, b"if (phys >= kNetNotifyPhys) {", b"if (netOn && phys >= kNetNotifyPhys) {")
    change(core, b"deviceDescriptor(data, cap, productId); break;",
           b"deviceDescriptor(data, cap, productId); if (n && netOn) data[12] = 1; break;")
    change(core, b"      if (index >= 2 * portCount) return stall;",
           b"      if (netOn || !configured() || index != 0) return stall;")
    change(core, b"if (in || length || index >= interfaces() || !stats.configuration) return stall;",
           b"if (in || length || recipient != 1 || index >= interfaces() || !stats.configuration) return stall;")
    change(core, b"if (in || length || value > 1 || !stats.address) return stall;",
           b"if (in || length || recipient || index || value > 1 || !stats.address) return stall;")
    change(core, b"  uint16_t netSeq;", b"""\
  unsigned nxNetLimit = ncm::kMaxDatagrams, nxNetOut = 0;
  uint16_t netSeq;""")
    change(core, b"    switch (request) {\n    case GET_NTB_PARAMETERS:", b"""\
    if (!configured() || (in && (!length || value))) return stall;
    switch (request) {
    case GET_NTB_PARAMETERS:""")
    change(core, b"      if (in || length) return stall;\n      netStats.filter = value;",
           b"      if (in || length || value > 31) return stall;\n      netStats.filter = value;")
    change(core, b"""\
    case SET_NTB_INPUT_SIZE:
    case SET_MAX_DATAGRAM_SIZE:
    case SET_NET_ADDRESS:
    case SET_ETHERNET_MULTICAST_FILTERS:
      if (in || length > Layout::kEp0Bytes || (request == SET_NTB_INPUT_SIZE && length != 4 && length != 8)) return stall;
      if (!length) return none;""", b"""\
    case SET_NTB_INPUT_SIZE:
      if (in || value || (length != 4 && length != 8) || netAlt != 0) return stall;
      nxNetOut = length;""")
    change(core, b"        if (phys == 0 && outPort >= 0) dataOut(residual <= ep[0].posted ? ep[0].posted - residual : 0);", b"""\
        if (phys == 0 && outPort >= 0) {
          const auto bytes = residual <= ep[0].posted ? ep[0].posted - residual : 0;
          if (outPort == int(kNetSlot)) {
            const auto *p = h->dma() + Layout::kEp0;
            if (!netOn || bytes != nxNetOut || ncm::rd32(p) < ncm::kNtbMinIn ||
                (bytes == 8 && ncm::rd16(p + 6))) { stallRestart(); return; }
            const unsigned frames = bytes == 8 ? ncm::rd16(p + 4) : 0;
            nxNetLimit = frames && frames < ncm::kMaxDatagrams ? frames : ncm::kMaxDatagrams;
          }
          dataOut(bytes);
        }""")
    change(core, b"    while (const uint32_t room = w.room()) {",
           b"    while (const uint32_t room = w.room()) {\n      if (w.count() >= nxNetLimit) break;")
    change(core, b"    endXfer(kNetInPhys);\n    ep[kNetOutPhys].configured", b"""\
    endXfer(kNetInPhys);
    endXfer(kNetNotifyPhys);
    if (wedged_) return false;
    if (netAlt == 1) h->netLink(false, 0);
    netAlt = 0;
    netStats.alt = 0;
    ep[kNetOutPhys].configured""")
    change(core, b'      endXfer(kNetNotifyPhys);   // a "connected" the host has not read yet is not true any more',
           b"      nxNetLimit = ncm::kMaxDatagrams;")
    change(core, b"    netAlt = netAltNew;", b"    netAlt = netAltNew;\n    pendNetAlt = false;")
    change(core, b"    netStats.ntbInSize = ncm::kNtbMax;\n    if (was)",
           b"    netStats.ntbInSize = ncm::kNtbMax;\n    nxNetLimit = ncm::kMaxDatagrams;\n    if (was)")
    change(core, b"        netReceived(residual <= e.posted ? e.posted - residual : 0);", b"""\
        if (netAlt != 1 || e.posted != ncm::kNtbMax || residual > e.posted) {
          markWedged("NX729J invalid NCM completion", phys); return;
        }
        netReceived(e.posted - residual);""")
    change("Ncm.h", b"#include <stdint.h>", b'#include <stdint.h>\n#include "NxNcmBlock.h"')
    change("Ncm.h", b"  wr16(o + 26, 0);       // wNtbOutMaxDatagrams: no limit",
           b"  wr16(o + 26, kMaxDatagrams);   // wNtbOutMaxDatagrams")
    change("Ncm.h", b"  NtbResult r;", b"""\
  NtbResult r;
  if (!nx_usb::ncm::valid(b, got)) { r.error = "invalid NX729J NTB16"; return r; }""")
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
