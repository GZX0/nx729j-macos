#!/usr/bin/env python3
"""Check the ADSP interrupt wiring in every Kalama vendor_boot v4 base DTB.

Usage: python scripts/nx729j-adsp-irqs.py path/to/images/vendor_boot.img
Uses the sibling UniXNU checkout or UNIXNU_ROOT. No overlays are applied.
Static wiring cannot establish live IRQ ownership, mask state or PAS readiness.
"""
import json
import os
from pathlib import Path
import runpy
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
CORE = Path(os.environ.get("UNIXNU_ROOT", ROOT.parent / "UniXNU"))
sys.path.insert(0, str(CORE / "scripts"))
from unixnu.devicetree import physical, read_fdt, registers
from unixnu.util import Error

ROM = runpy.run_path(str(ROOT / "scripts/nx729j-rom-compare.py"))
BITS = {"fatal": 0, "ready": 1, "handover": 2, "stop-ack": 3, "shutdown-ack": 7}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def base_trees(stream):
    # Seek past the ramdisk. Searching for FDT_MAGIC can also match embedded
    # payloads, recovery data or unrelated bytes after the advertised section.
    header = stream.read(4096)
    require(len(header) == 4096 and struct.unpack_from("<8sII", header) == (b"VNDRBOOT", 4, 4096),
            "expected vendor_boot v4")
    ramdisk, = struct.unpack_from("<I", header, 24)
    size, remaining = struct.unpack_from("<II", header, 2096)
    require(size == 2128 and 40 <= remaining <= 16 << 20, "invalid vendor_boot DTB section")
    stream.seek(4096 + ((ramdisk + 4095) & ~4095))
    index = 0
    while remaining:
        index += 1
        require(index <= 64 and remaining >= 40, "invalid base DTB count or trailing bytes")
        head = stream.read(40)
        require(len(head) == 40, "truncated DTB header")
        magic, length, structure, strings, _, _, _, _, names, tokens = struct.unpack(">10I", head)
        require(magic == 0xd00dfeed and 40 <= structure < structure + tokens <= strings
                and strings < strings + names <= length <= min(remaining, 2 << 20), "invalid DTB bounds")
        data = head + stream.read(length - 40)
        require(len(data) == length, "truncated DTB")
        yield read_fdt(data)
        remaining -= length


def region(node):
    require(node.parent is not None, "register window requires a parent bus")
    windows = registers(node)
    require(windows and windows[0][1] > 0, "missing register window")
    address, length = windows[0]
    return physical(node.parent, address, length), length


def route(root):
    require(root.strings("compatible") in (["qcom,kalama"], ["qcom,kalamap"]), "wrong SoC family")
    handles, processors = {}, []
    for node in root.walk():
        if "qcom,kalama-adsp-pas" in node.strings("compatible"):
            processors.append(node)
        keys = {"phandle", "linux,phandle"} & node.properties.keys()
        if keys:
            values = {node.scalar(key) for key in keys}
            require(len(values) == 1, "conflicting phandle aliases")
            handle = values.pop()
            require(0 < handle < 0xffffffff and handle not in handles, "invalid or duplicate phandle")
            handles[handle] = node

    def resolve(handle):
        node = handles.get(handle)
        require(node is not None and node.enabled(), "missing or disabled provider")
        return node

    def interrupt_parent(node):
        require("interrupts-extended" not in node.properties, "unexpected extended IRQ list")
        while node is not None and "interrupt-parent" not in node.properties:
            node = node.parent
        require(node is not None, "missing interrupt-parent")
        return resolve(node.scalar("interrupt-parent"))

    def controller(node, width, compat=None):
        require(node.properties.get("interrupt-controller") == b"" and node.scalar("#interrupt-cells") == width
                and (not compat or compat in node.strings("compatible")), "wrong interrupt controller")

    require(len(processors) == 1 and processors[0].enabled(), "expected one enabled ADSP")
    adsp = processors[0]
    names = adsp.strings("interrupt-names")
    cells = adsp.cells("interrupts-extended")
    require(len(names) == len(BITS) + 1 and set(names) == {"wdog", *BITS}
            and len(cells) == 3 * len(names), "ambiguous ADSP interrupt table")
    # Vendor lists handover before ready. Bind by name, never by list index.
    irqs = {name: cells[i*3:i*3+3] for i, name in enumerate(names)}
    handle, pin, trigger = irqs["wdog"]
    pdc = resolve(handle)
    controller(pdc, 2, "qcom,pdc")
    require(region(pdc) == (0xb220000, 0x30000) and (pin, trigger) == (6, 1), "wrong PDC watchdog")
    ranges = pdc.cells("qcom,pdc-ranges")
    require(len(ranges) % 3 == 0, "bad PDC ranges")
    # Linux drivers/irqchip/qcom-pdc.c hands a zero-based SPI to the GIC.
    segments = list(zip(ranges[::3], ranges[1::3], ranges[2::3]))
    matches = [base + pin - start for start, base, count in segments if start <= pin < start + count]
    require(matches == [486] and sum(base <= 486 < base + count for _, base, count in segments) == 1,
            "wrong or ambiguous watchdog SPI")
    gic = interrupt_parent(pdc)
    controller(gic, 3, "arm,gic-v3")
    require(region(gic)[0] == 0x17100000, "unexpected GIC")

    slave = resolve(irqs["fatal"][0])
    controller(slave, 2)
    require(slave.strings("qcom,entry-name") == ["slave-kernel"], "wrong SMP2P input")
    for name, bit in BITS.items():
        provider, index, flags = irqs[name]
        require(resolve(provider) is slave and index == bit and flags == 0, f"wrong vendor SMP2P {name}")
    smp = slave.parent
    require(smp is not None and smp.strings("compatible") == ["qcom,smp2p"]
            and smp.cells("qcom,smem") == [443, 429] and smp.scalar("qcom,local-pid") == 0
            and smp.scalar("qcom,remote-pid") == 2, "wrong SMP2P link")
    stop = adsp.cells("qcom,smem-states")
    require(adsp.strings("qcom,smem-state-names") == ["stop"] and len(stop) == 2 and stop[1] == 0,
            "bad SMP2P stop bit")
    master = resolve(stop[0])
    require(master.parent is smp and master.strings("qcom,entry-name") == ["master-kernel"]
            and master.scalar("#qcom,smem-state-cells") == 1, "wrong SMP2P output")

    ipcc = interrupt_parent(smp)
    controller(ipcc, 3, "qcom,ipcc")
    require(region(ipcc) == (0x408000, 4096) and interrupt_parent(ipcc) is gic
            and ipcc.cells("interrupts") == [0, 229, 4] and ipcc.scalar("#mbox-cells") == 2,
            "wrong IPCC route")
    edges = [n for n in adsp.children if n.name == "glink-edge"]
    require(len(edges) == 1 and edges[0].enabled() and edges[0].scalar("qcom,remote-pid") == 2,
            "missing ADSP GLINK")
    for endpoint, signal in ((smp, 2), (edges[0], 0)):
        mailbox = endpoint.cells("mboxes")
        require(interrupt_parent(endpoint) is ipcc and endpoint.cells("interrupts") == [3, signal, 1]
                and len(mailbox) == 3 and resolve(mailbox[0]) is ipcc and mailbox[1:] == [3, signal],
                "wrong LPASS doorbell")
    return {"wdog": {"pdc_pin": pin, "rising": True, "spi": matches[0], "intid": 32 + matches[0]},
            "ipcc": {"spi": 229, "intid": 261, "client": 3, "smp2p": 2, "glink": 0},
            "smem": smp.cells("qcom,smem"), "slave_bits": BITS.copy(), "stop_bit": stop[1]}


def check(stream):
    wiring = None
    count = 0
    for tree in base_trees(stream):
        count += 1
        try:
            current = route(tree)
            require(wiring is None or current == wiring, "base DTBs disagree")
            wiring = current
        except ValueError as exc:
            raise ValueError(f"DTB {count}: {exc}") from exc
    return {"base_dtbs": count, "wiring": wiring, "overlays_applied": False, "runtime_checked": False}


def main(args):
    if args in (["--help"], ["-h"]):
        print(__doc__)
        return 0
    try:
        require(len(args) == 1, "expected path to vendor_boot.img")
        path = ROM["local_path"](args[0])
        require(path.name == "vendor_boot.img" and ROM["checked"](path), "expected local vendor_boot.img")
        with path.open("rb") as stream:
            report = check(stream)
    except (Error, UnicodeError, OSError, RecursionError, struct.error):
        print("Invalid or inaccessible vendor_boot device tree.", file=sys.stderr)
        return 2
    except ValueError as exc:
        print(str(exc), file=sys.stderr)
        return 2
    print(json.dumps(report, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
