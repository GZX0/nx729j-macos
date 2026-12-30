#!/usr/bin/env python3
"""Check ADSP interrupts, shared clocks and supply requests in every Kalama base DTB.

Usage: python scripts/nx729j-adsp-irqs.py [--a17-spi-word] path/to/images/vendor_boot.img
--a17-spi-word also checks SPI 480..511 consumers across all seven A17 base DTBs.
Uses the sibling UniXNU checkout or UNIXNU_ROOT. No overlays are applied.
Static wiring cannot establish live IRQ ownership, rail or clock state, or PAS readiness.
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


def named_clock(node, name, resolve):
    # Even within one PCIe clock table some providers take no argument.
    names, cells = node.strings("clock-names"), node.cells("clocks")
    require(name in names and all(names) and len(names) == len(set(names)), "ambiguous clock names")
    clocks = {}
    pos = 0
    for key in names:
        require(pos < len(cells), "missing clock specifier")
        controller = resolve(cells[pos])
        width = controller.scalar("#clock-cells")
        pos += 1
        require(pos + width <= len(cells), "truncated clock specifier")
        clocks[key] = (controller, cells[pos:pos + width])
        pos += width
    require(pos == len(cells), "unnamed clock specifier")
    return clocks[name]


def rpmh_resources(rsc, adsp, pcie, resolve):
    # Vendor rpmh-rsc.c looks up the register window by name and the
    # interrupt by DRV number. The three windows have separate SPIs.
    drivers = [n for n in rsc.children if n.enabled() and n.cells("qcom,drv-id") == [2]]
    require(len(drivers) == 1 and drivers[0].cells("qcom,tcs-offset") == [0xd00],
            "wrong apps_rsc DRV2 or TCS offset")
    drv = drivers[0]
    # The DRV configuration register reports capacity only. The A17
    # channel assigns the first three slots to active requests in order.
    channels = [n for n in drv.children if n.enabled() and
                (n.name.startswith("channel@") or "qcom,tcs-config" in n.properties)]
    require(len(channels) == 1 and channels[0].name == "channel@0"
            and channels[0].cells("qcom,tcs-config") == [2, 3, 0, 2, 1, 2, 3, 0, 4, 1]
            and all("qcom,tcs-config" not in n.properties for n in (rsc, drv)),
            "review apps_rsc DRV2 TCS layout")
    names, windows = rsc.strings("reg-names"), registers(rsc)
    require(rsc.cells("qcom,drv-count") == [3] and len(windows) == len(names) == 3
            and set(names) == {"drv-0", "drv-1", "drv-2"}, "ambiguous apps_rsc windows")
    address, length = windows[names.index("drv-2")]
    base = physical(rsc.parent, address, length)
    require((base, length) == (0x17a20000, 0x10000), "wrong apps_rsc DRV2 window")
    irqs = rsc.cells("interrupts")
    require(len(irqs) == 9 and irqs[6:] == [0, 5, 4], "wrong apps_rsc DRV2 interrupt")

    xo, xo_id = named_clock(adsp, "xo", resolve)
    ref, ref_id = named_clock(pcie, "pcie_ref_clk_src", resolve)
    require(xo is ref and xo.parent is drv and "qcom,kalama-rpmh-clk" in xo.strings("compatible")
            and xo_id == ref_id == [0], "ADSP and PCIe0 must share RPMh clock 0")

    names = adsp.strings("reg-names")
    require(len(names) == 2 and set(names) == {"cx", "mx"}, "wrong ADSP supply names")
    rails = {}
    for name, expected in (("cx", "lcx.lvl"), ("mx", "lmx.lvl")):
        # The consumer references a regulator output, not its ARC parent.
        arc = resolve(adsp.scalar(f"{name}-supply")).parent
        request = adsp.cells(f"{name}-uV-uA")
        require(arc is not None and arc.parent is drv and "qcom,rpmh-arc-regulator" in arc.strings("compatible")
                and arc.strings("qcom,resource-name") == [expected] and request == [384, 0],
                f"wrong ADSP {name} regulator or request")
        rails[name] = {"resource": expected, "request": request}
    return {"rsc": {"drv": 2, "base": base, "tcs_offset": drv.scalar("qcom,tcs-offset"),
                    "spi": irqs[7], "intid": 32 + irqs[7]},
            "shared_xo": {"controller": "qcom,kalama-rpmh-clk", "id": xo_id[0],
                          "adsp": "xo", "pcie0": "pcie_ref_clk_src"},
            "rails": rails}


def shared_spi_word(root, segments, pdc, gic, resolve, interrupt_parent):
    """A17 static declarations only. The reported masks are not register values."""
    mapping, parents = {}, set()
    for pin, spi, count in segments:
        require(count and pin + count <= 143 and spi + count <= 0x64 * 8,
                "invalid A17 PDC range")
        for i in range(count):
            require(pin + i not in mapping and spi + i not in parents, "overlapping A17 PDC ranges")
            mapping[pin + i] = spi + i
            parents.add(spi + i)
    require([mapping.get(pin) for pin in range(32)] == list(range(480, 512)),
            "wrong shared SPI word mapping")
    # Validate the six neighboring read-only samples as well as the
    # target. The kernel compares only mapped bits, not reserved holes.
    covered = {}
    for spi in parents:
        at = (spi // 32) * 4
        covered[at] = covered.get(at, 0) | (1 << (spi % 32))
    require(len(mapping) == 143 and covered == {
        0x04: 0x80000000, 0x1c: 0xf8000000, 0x3c: 0xffffffff, 0x40: 0xffffffff,
        0x44: 0x3fffffff, 0x4c: 0xfffffffe, 0x58: 0x00fff000,
    }, "review A17 PDC aperture coverage")

    def specifiers(node):
        # An extended list may mix interrupt providers of different widths.
        extended = "interrupts-extended" in node.properties
        if extended:
            require("interrupts" not in node.properties, "ambiguous interrupt list")
            cells = node.cells("interrupts-extended")
        else:
            provider = interrupt_parent(node)
            cells = node.cells("interrupts")
        require(cells, "empty IRQ specifier list")
        pos = 0
        while pos < len(cells):
            if extended:
                provider = resolve(cells[pos])
                pos += 1
            width = provider.scalar("#interrupt-cells")
            require(0 < width <= len(cells) - pos, "bad IRQ specifier length")
            yield provider, cells[pos:pos + width]
            pos += width

    # Include direct GIC references separately. An SPI number in this
    # range does not prove that a consumer traverses the PDC.
    expected = {
        481: (pdc, "qcom,spmi-pmic-arb", 0xc42d000, "periph_irq", 4),
        483: (pdc, "qcom,spmi-pmic-arb", 0xc432000, "periph_irq", 4),
        486: (pdc, "qcom,kalama-adsp-pas", 0x3000000, "wdog", 1),
        491: (pdc, "qcom,msm-eud", 0x88e0000, "eud_irq", 4),
        494: (pdc, "qcom,dwc-usb3-msm", 0xa600000, "dp_hs_phy_irq", 1),
        495: (pdc, "qcom,dwc-usb3-msm", 0xa600000, "dm_hs_phy_irq", 1),
        497: (pdc, "qcom,dwc-usb3-msm", 0xa600000, "ss_phy_irq", 4),
        **{506 + i: (gic, "qcom,tsens-v2", 0xc271000 + 0x1000 * i, "uplow", 4) for i in range(3)},
    }
    seen = set()
    for node in root.walk():
        if not node.enabled():
            continue
        require("interrupt-map" not in node.properties, "review A17 interrupt nexus")
        if not ("interrupts" in node.properties or "interrupts-extended" in node.properties):
            continue
        irqs = list(specifiers(node))
        for index, (provider, spec) in enumerate(irqs):
            if provider is pdc:
                require(spec[0] in mapping, "unmapped PDC interrupt")
                spi = mapping[spec[0]]
            elif provider is gic and spec[0] == 0:
                spi = spec[1]
            else:
                continue
            if not 480 <= spi < 512:
                continue
            require(spi in expected and spi not in seen, "unrecognized or duplicate shared SPI")
            parent, compat, address, name, mode = expected[spi]
            names = node.strings("interrupt-names")
            require(provider is parent and spec[-1] == mode and compat in node.strings("compatible")
                    and region(node)[0] == address and len(irqs) == len(names) == len(set(names))
                    and names[index] == name, f"wrong shared SPI {spi} consumer or trigger")
            seen.add(spi)
    require(seen == set(expected), "missing shared SPI consumer")

    def mask(controller, mode):
        return sum(1 << (spi - 480) for spi, entry in expected.items()
                   if entry[0] is controller and entry[-1] == mode)

    return {"first_spi": 480, "last_spi": 511, "first_pin": 0, "last_pin": 31,
            "offset": 0x3c, "address": 0x1740012c, "pdc_rising": mask(pdc, 1),
            "pdc_high": mask(pdc, 4), "direct_gic_high": mask(gic, 4)}


def route(root, *, a17_spi_word=False):
    require(root.strings("compatible") in (["qcom,kalama"], ["qcom,kalamap"]), "wrong SoC family")
    handles, processors, apps, pcie0 = {}, [], [], []
    for node in root.walk():
        compat = node.strings("compatible")
        if "qcom,kalama-adsp-pas" in compat:
            processors.append(node)
        if "qcom,rpmh-rsc" in compat and node.enabled() and node.strings("label") == ["apps_rsc"]:
            apps.append(node)
        if "qcom,pci-msm" in compat and node.enabled() and node.cells("cell-index") == [0]:
            pcie0.append(node)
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
    regs = registers(pdc)
    require(len(regs) == 2 and regs[1][1] == 0x64 and physical(pdc.parent, *regs[1]) == 0x174000f0
            and "qcom,scm-spi-cfg" not in pdc.properties, "review PDC SPI access")
    ranges = pdc.cells("qcom,pdc-ranges")
    require(len(ranges) % 3 == 0, "bad PDC ranges")
    # Linux drivers/irqchip/qcom-pdc.c hands a zero-based SPI to the GIC.
    segments = list(zip(ranges[::3], ranges[1::3], ranges[2::3]))
    matches = [base + pin - start for start, base, count in segments if start <= pin < start + count]
    require(matches == [486] and sum(base <= 486 < base + count for _, base, count in segments) == 1,
            "wrong or ambiguous watchdog SPI")
    spi_word, spi_bit = divmod(matches[0], 32)
    require(4 * spi_word + 4 <= regs[1][1], "watchdog SPI outside PDC resource")
    gic = interrupt_parent(pdc)
    controller(gic, 3, "arm,gic-v3")
    require(region(gic)[0] == 0x17100000, "unexpected GIC")
    require(len(apps) == 1 and interrupt_parent(apps[0]) is gic, "expected one apps_rsc on the same GIC")
    require(len(pcie0) == 1, "expected one enabled PCIe0")
    resources = rpmh_resources(apps[0], adsp, pcie0[0], resolve)
    if a17_spi_word:
        resources["spi_word"] = shared_spi_word(root, segments, pdc, gic, resolve, interrupt_parent)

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
    return {**resources,
            "wdog": {"pdc_pin": pin, "rising": True, "spi": matches[0], "intid": 32 + matches[0],
                     "spi_offset": 4 * spi_word, "spi_bit": spi_bit},
            "ipcc": {"spi": 229, "intid": 261, "client": 3, "smp2p": 2, "glink": 0},
            "smem": smp.cells("qcom,smem"), "slave_bits": BITS.copy(), "stop_bit": stop[1]}


def check(stream, *, a17_spi_word=False):
    wiring = None
    count = 0
    for tree in base_trees(stream):
        count += 1
        try:
            current = route(tree, a17_spi_word=a17_spi_word)
            require(wiring is None or current == wiring, "base DTBs disagree")
            wiring = current
        except (ValueError, Error) as exc:
            raise ValueError(f"DTB {count}: {exc}") from exc
    if a17_spi_word:
        require(count == 7, "expected seven A17 base DTBs")
    return {"base_dtbs": count, "wiring": wiring, "overlays_applied": False, "runtime_checked": False}


def main(args):
    if args in (["--help"], ["-h"]):
        print(__doc__)
        return 0
    try:
        a17_spi_word = args[:1] == ["--a17-spi-word"]
        if a17_spi_word:
            args = args[1:]
        require(len(args) == 1, "expected path to vendor_boot.img")
        path = ROM["local_path"](args[0])
        require(path.name == "vendor_boot.img" and ROM["checked"](path), "expected local vendor_boot.img")
        with path.open("rb") as stream:
            report = check(stream, a17_spi_word=a17_spi_word)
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
