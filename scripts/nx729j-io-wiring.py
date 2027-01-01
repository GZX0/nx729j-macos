#!/usr/bin/env python3
"""Verify selected NX729J board routes in local HyperOS4 vendor_boot and dtbo images.

Usage: python scripts/nx729j-io-wiring.py DIRECTORY [--modules-load FILE] [--qmp-header FILE] [--sensors] [--accessories] [--drivers]
DIRECTORY may contain images/ or the images themselves. FILE, when supplied,
is the vendor_dlkm modules.load manifest. Does not mount, apply or flash images.
"""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import re
import struct
import sys

DT = runpy.run_path(str(Path(__file__).with_name("nx729j-adsp-irqs.py")))
ROM, require, Error = DT["ROM"], DT["require"], DT["Error"]
UNKNOWN = 0xffffffff
AUX = bytes.fromhex("2000 2413 28a4 2c00 300a 3426 380a 3c03 40b7 4403")
RAILS = {
    "L9B": ("ldob9", 2960000, 3008000),
    "L1E": ("ldoe1", 880000, 912000), "L3E": ("ldoe3", 1200000, 1200000),
    "L3F": ("ldof3", 880000, 912000), "pm_humu_l5": ("ldob5", 3104000, 3104000),
    "pm_humu_l15": ("ldob15", 1800000, 1800000), "pm_humu_l16": ("ldob16", 2800000, 2800000),
}
MODULES = ("soc_fan.ko", "max31760_fan.ko", "pwm-qti-lpg.ko", "radio-i2c-rtc6226-qca.ko")
QMP_HEADER = "5df10871c8e3ce90d3c38c2e54d6624630452ef510729d9548a49bbfd8ac67d3"
QMP_VENDOR = "28b5b8492de9347f5cd6d9dd4f8cc11661c643c519ee9ba74ea3903ddb8335e7"


def qmp_header(data):
    # The same file is reproduced by gen-qmp-usb3-table.py on Linux 6.18.66.
    data = data.replace(b"\r\n", b"\n")
    require(hashlib.sha256(data).hexdigest() == QMP_HEADER, "unreviewed QMP header")
    sequence = [(int(off, 16), int(val, 16)) for off, val in re.findall(
        rb"^ \{(0x[0-9a-f]+), (0x[0-9a-f]+)\},$", data, re.M)]
    require(len(sequence) == len(dict(sequence)) == 165, "invalid QMP table")
    return sequence


def check_qmp(node, reference):
    require(node.strings("compatible") == ["qcom,usb-ssphy-qmp-dp-combo"]
            and node.strings("clock-names") == ["aux_clk", "pipe_clk", "pipe_clk_mux",
                "pipe_clk_ext_src", "ref_clk_src", "ref_clk", "com_aux_clk"]
            and node.strings("reset-names") == ["global_phy_reset", "phy_reset"]
            and node.cells("qcom,qmp-phy-reg-offset") == [
                0x1c14, 0x1f08, 0x1f14, 0x1c40, 0x1c00, 0x1c44,
                0xffff, 8, 4, 0x1c, 0, 0x10, 0x1e00], "wrong QMP controls")
    name = "qcom,qmp-phy-init-seq"
    require(hashlib.sha256(node.properties.get(name, b"")).hexdigest() == QMP_VENDOR,
            "unreviewed vendor QMP sequence")
    values = node.cells(name)
    seq = list(zip(values[::2], values[1::2]))
    require(len(seq) == len(dict(seq)) == 165 and all(
        0x1000 <= off < 0x2000 and not off % 4 and val <= 255 for off, val in seq), "invalid QMP data")
    if reference is not None:
        require(len(reference) == len(seq) and dict(reference) == dict(seq), "Linux and ROM QMP values differ")
        return reference == seq
    return None


def manifest(data):
    require(0 < len(data) <= 1 << 20 and b"\0" not in data, "invalid modules.load")
    names = [line.strip().split("/")[-1] for line in data.decode("ascii").splitlines()]
    require(all(names.count(name) == 1 for name in MODULES), "review vendor_dlkm modules.load")
    return list(MODULES)


def overlays(stream):
    header = stream.read(32)
    require(len(header) == 32, "truncated DTBO header")
    magic, total, hs, es, count, start, page, version = struct.unpack(">8I", header)
    require((magic, hs, es, start, page, version) == (0xd7b7ab1e, 32, 32, 32, 4096, 0)
            and 1 <= count <= 128 and start + es * count <= total <= 32 << 20
            and stream.seek(0, 2) >= total, "unsupported DTBO table")
    stream.seek(start)
    rows = [struct.unpack(">8I", stream.read(es))[:2] for _ in range(count)]
    end = start + es * count
    for pos, size in sorted((pos, size) for size, pos in rows):
        require(40 <= size <= 4 << 20 and end <= pos <= total - size, "overlapping or invalid DTBO region")
        end = pos + size
    for size, pos in rows:
        stream.seek(pos)
        blob = stream.read(size)
        require(len(blob) == size and struct.unpack_from(">II", blob) == (0xd00dfeed, size),
                "entry is not an exact FDT")
        yield DT["read_fdt"](blob)


class Tree:
    def __init__(self, root):
        self.nodes, self.handles = {}, {}
        for node in root.walk():
            parts, item = [], node
            while item.parent:
                require(item.name not in ("", ".", "..") and "/" not in item.name, "invalid node name")
                parts.append(item.name)
                item = item.parent
            path = "/" + "/".join(reversed(parts))
            require(path not in self.nodes, "duplicate FDT path")
            self.nodes[path] = node
            if path.startswith("/__"):
                continue
            values = [node.scalar(k) for k in ("phandle", "linux,phandle") if k in node.properties]
            if values:
                key = values[0]
                require(key not in (0, UNKNOWN) and len(set(values)) == 1 and key not in self.handles,
                        "ambiguous phandle")
                self.handles[key] = node

    def get(self, path):
        node = self.nodes.get(path)
        require(node and node.enabled(), f"missing or disabled {path}")
        return node

    def symbol(self, key):
        paths = self.get("/__symbols__").strings(key)
        require(len(paths) == 1 and not paths[0].startswith("/__"), f"ambiguous base symbol {key}")
        return self.get(paths[0])

    def points(self, node, key, target, index=0):
        words = node.cells(key)
        require(index < len(words) and self.handles.get(words[index]) is target, f"wrong {key} reference")


class Overlay(Tree):
    def __init__(self, root):
        super().__init__(root)
        self.refs = {}
        fix = self.get("/__fixups__")
        for label in fix.properties:
            for route in fix.strings(label):
                path, key, offset = route.rsplit(":", 2)
                loc = path, key, int(offset)
                require(loc not in self.refs, "duplicate external fixup")
                self.refs[loc] = label

    def external(self, path, key, label, offset=0):
        data = self.get(path).properties.get(key, b"")
        require(len(data) >= offset + 4 and struct.unpack_from(">I", data, offset)[0] == UNKNOWN
                and self.refs.get((path, key, offset)) == label, f"wrong {key} link to {label}")
        slots = self.nodes.get("/__local_fixups__" + path)
        require(not slots or offset not in slots.cells(key), "external reference also local")

    def local(self, path, key, targets):
        offsets = self.get("/__local_fixups__" + path).cells(key)
        require(offsets == [4 * i for i in range(len(targets))], f"wrong local {key} fixups")
        for i, target in enumerate(targets):
            require((path, key, i * 4) not in self.refs, "local reference also external")
            self.points(self.get(path), key, self.get(target), i)


def fragment(i):
    return f"/fragment@{i}/__overlay__"


def check_audio(o):
    # The Qualcomm enumerator stores DevId0 in the low byte of the
    # first word. Interpreting reg as an ordinary BE address swaps IDs.
    for i, label in ((51, "lpass_cdc"), (53, "soc"), (62, "qupv3_hub_i2c4"), (72, "qupv3_hub_i2c4")):
        o.external(f"/fragment@{i}", "target", label)
    codec = fragment(51) + "/wcd938x-codec"
    c = o.get(codec)
    require(c.strings("compatible") == ["qcom,wcd938x-codec"] and c.cells("qcom,split-codec") == [1],
            "expected WCD938x split codec")
    rst = fragment(53) + "/msm_cdc_pinctrl@32"
    o.local(codec, "qcom,wcd-rst-gpio-node", [rst])
    for i, state in enumerate(("active", "sleep")):
        o.external(rst, f"pinctrl-{i}", "wcd938x_reset_" + state)
    for supply, label, uv in (("vddio", "L15B", 1800000), ("vdd-rxtx", "L15B", 1800000),
                               ("vdd-buck", "L15B", 1800000), ("vdd-mic-bias", "BOB1", 3700000)):
        o.external(codec, f"cdc-{supply}-supply", label)
        require(c.cells(f"qcom,cdc-{supply}-voltage") == [uv, uv], "wrong codec supply")
    require([c.scalar(f"qcom,cdc-micbias{i}-mv") for i in range(1, 5)] == [2500, 2700, 2500, 2500],
            "wrong microphone bias")
    for name, node, address, master, irqs, uid, ports in (
        ("rx", "rx-macro@6AC0000/rx_swr_master", 0x6ad0000, 2, [0, 155, 4], 4, [1, 2, 3, 4, 5]),
        ("tx", "va-macro@6D44000/va_swr_master", 0x6d30000, 3, [0, 496, 4, 0, 520, 4], 3, [2, 2, 3, 4]),
    ):
        path = fragment(51) + "/" + node
        devpath = path + f"/wcd938x-{name}-slave"
        m, d = o.get(path), o.get(devpath)
        require(m.strings("compatible") == ["qcom,swr-mstr"] and m.cells("swrm-io-base") == [address, 0]
                and m.cells("qcom,swr_master_id") == [master] and m.cells("interrupts") == irqs,
                "wrong SM8550 SoundWire master")
        o.local(codec, f"qcom,{name}-slave", [devpath])
        reg = d.cells("reg")
        require(d.strings("compatible") == ["qcom,wcd938x-slave"] and len(reg) == 2 and reg[0] < 1 << 16,
                "wrong SoundWire peripheral")
        raw = struct.pack("<IH", reg[1], reg[0])
        require(raw == bytes([0x20 | uid, 0x02, 0x17, 0x01, 0x0d, 0]), "wrong WCD938x identity")
        # Join the codec's five-word tuples to the master's three-word
        # table by channel ID. Indices on the codec start at zero here.
        master_map, channels = m.cells("qcom,swr-port-mapping"), c.cells(f"qcom,{name}_swr_ch_map")
        require(len(master_map) % 3 == 0 and len(channels) == (40 if name == "rx" else 65),
                "invalid SoundWire map length")
        by_id = {ch: (port, mask) for port, ch, mask in zip(*[iter(master_map)] * 3)}
        require(len(by_id) * 3 == len(master_map), "duplicate SoundWire master channel")
        mapped = [set() for _ in ports]
        stereo = []
        for i, ch, mask, lane, master_ch in zip(*[iter(channels)] * 5):
            require(i < len(ports) and lane == 0 and mask in (1, 2, 4, 8) and master_ch in by_id,
                    "invalid SoundWire channel")
            port, target = by_id[master_ch]
            mapped[i].add(port)
            if i == 0:
                stereo.append((ch, mask, master_ch, target))
        require(mapped == [{p} for p in ports], "codec does not match Linux port map")
        require(stereo == ([(14, 1, 14, 1), (15, 2, 15, 2)] if name == "rx"
                           else [(30, 1, 46, 1), (31, 2, 47, 2)]), "wrong headphone or ADC1/2 channels")
    motor = o.get(fragment(62) + "/haptic_hv_r@5A")
    require(motor.cells("reg") == [0x5a] and motor.strings("compatible") == ["awinic,haptic_hv_r"],
            "wrong shared I2C4 motor")
    for addr, gpio in ((0x34, 121), (0x35, 123)):
        path = fragment(72) + f"/tfa98xx@{addr:x}"
        a = o.get(path)
        require(a.strings("compatible") == ["tfa,tfa98xx"] and a.cells("reg") == [addr]
                and a.cells("reset-polarity") == [1], "wrong TFA topology")
        for key, pin in (("reset-gpio", gpio), ("irq-gpio", gpio+1)):
            o.external(path, key, "tlmm")
            require(a.cells(key)[1:] == [pin, 0], "wrong TFA pin")


def check_trigger(o, side):
    number, label, addr, irq, index = ((76, "qupv3_se8_i2c", 0x12, 62, 1),
                                       (75, "qupv3_hub_i2c3", 0x13, 63, 0))[side]
    o.external(f"/fragment@{number}", "target", label)
    block = o.get(fragment(number))
    path = fragment(number) + f"/aw9620x_sar@{addr:x}"
    sensor = o.get(path)
    require(block.properties == {"status": b"ok\0"} and len(block.children) == 1 and not sensor.children
            and sensor.strings("compatible") == [f"awinic,aw9620x_sar_{index}"] and sensor.cells("reg") == [addr]
            and sensor.cells("sar-num") == [index] and sensor.cells("channel_use_flag") == [1]
            and sensor.cells("interrupts") == [irq, 0] and sensor.cells("irq-gpio")[1:] == [irq, 0],
            "wrong shoulder SAR route")
    for key, target in ((f"vcc{index}-supply", "L9B"), ("irq-gpio", "tlmm"), ("interrupt-parent", "tlmm")):
        o.external(path, key, target)
    for i, state in enumerate(("default", "active", "suspend")):
        pin = fragment(67) + f"/aw_int_{state}_sar{index}"
        o.local(path, f"pinctrl-{i}", [pin])
        require(o.get(pin + "/mux").strings("pins") == o.get(pin + "/config").strings("pins")
                == [f"gpio{irq}"] and o.get(pin + "/mux").strings("function") == ["gpio"], "wrong SAR pin")


def check_accessories(o):
    for side, (i, name, hub, gpio) in enumerate(((64, "l", 5, 9), (62, "r", 4, 8))):
        check_trigger(o, side)
        o.external(f"/fragment@{i}", "target", f"qupv3_hub_i2c{hub}")
        o.external(f"/fragment@{i+1}", "target", "tlmm")
        node = fragment(i) + f"/haptic_hv_{name}@5A"
        motor, bus = o.get(node), o.get(fragment(i))
        require(bus.cells("qcom,clk-freq-out") == [1000000] and len(bus.children) == 1 and
                motor.cells("reg") == [0x5a] and motor.strings("compatible") == [f"awinic,haptic_hv_{name}"]
                and motor.cells("f0_pre") == [1700] and motor.properties.get("f0_cali_percent") == b"\x07",
                "review haptic route and profile")
        for key, pin in (("irq-gpio", gpio), ("reset-gpio", gpio + 52)):
            o.external(node, key, "tlmm")
            require(motor.cells(key)[1:] == [pin, 0], "wrong motor GPIO")
        irq = fragment(i+1) + f"/gpio{gpio}_input_pull_up"
        o.local(node, "pinctrl-0", [irq])
        mux, cfg = o.get(irq+"/mux"), o.get(irq+"/config")
        require(mux.strings("pins") == cfg.strings("pins") == [f"gpio{gpio}"] and
                mux.strings("function") == ["gpio"] and cfg.properties.get("input-enable") == b"" and
                cfg.properties.get("bias-pull-up") == b"", "wrong haptic input")
    amp = o.get(fragment(72))
    require(len(amp.children) == 2 and "qcom,clk-freq-out" not in amp.properties,
            "review second overlay on shared I2C4")


def accessory_routes(t, overlay):
    """Check the peer sharing each engine, including the second I2C4 overlay."""
    gcc = t.symbol("gcc").scalar("phandle")
    hub = "/soc/qcom,qupv3_i2c_geni_se@9c0000"
    bridge = t.get(hub)
    # The vendor lists the *same* physical S_AHB branch for both names.
    # I2C2 with FSA4480/RTC6226 is an unrelated, enabled shared client.
    require(bridge.strings("compatible") == ["qcom,geni-se-qup"]
            and bridge.cells("reg") == [0x9c0000, 0x2000]
            and bridge.strings("clock-names") == ["m-ahb", "s-ahb"]
            and bridge.cells("clocks") == [gcc, 90, gcc, 90]
            and [n for n in bridge.children if n.enabled()] == [t.get(hub+"/i2c@988000")],
            "review shared I2C hub clocks and clients")
    checked, paths = [], [hub]
    for se, addr, irq, clock, pin, fragments in (
            (8, 0x880000, 373, 111, 56, (76,)), (3, 0x98c000, 467, 76, 22, (75,)),
            (4, 0x990000, 468, 78, 4, (62, 72)), (5, 0x994000, 469, 80, 6, (64,))):
        wrapper = "qupv3_2_geni_se@8c0000" if se == 8 else "qupv3_i2c_geni_se@9c0000"
        symbol = "qupv3_se8_i2c" if se == 8 else f"qupv3_hub_i2c{se}"
        path = f"/soc/qcom,{wrapper}/i2c@{addr:x}"
        require(t.get("/__symbols__").strings(symbol) == [path] and path in t.nodes,
                "wrong accessory controller")
        bus = t.nodes[path]
        require(not bus.enabled() and not bus.children and bus.strings("compatible") == ["qcom,i2c-geni"]
                and bus.cells("reg") == [addr, 0x4000] and bus.cells("interrupts") == [0, irq, 4]
                and bus.cells("clocks") == [gcc, clock] + ([] if se == 8 else [gcc, 69])
                and bus.strings("pinctrl-names") == ["default", "sleep"] and len(bus.cells("pinctrl-0")) == 2
                and "qcom,clk-freq-out" not in bus.properties, "review accessory engine")
        if se != 8:
            require(all(bus.properties.get(k) == b"" for k in ("qcom,i2c-hub", "qcom,rtl_se"))
                    and "dmas" not in bus.properties, "review I2C hub mode")
        paths.append(path)
        checked.extend((f"/fragment@{i}", symbol, path) for i in fragments)
        for lane, line in enumerate(("sda", "scl")):
            pinpath = f"/soc/pinctrl@f000000/{symbol}_pins/{symbol}_{line}_active"
            paths.append(pinpath)
            t.points(bus, "pinctrl-0", t.get(pinpath), lane)
            mux, cfg = t.get(pinpath+"/mux"), t.get(pinpath+"/config")
            fn = f"qup2_se0_l{lane}_mira" if se == 8 else f"i2chub0_se{se}_l{lane}"
            require(mux.strings("function") == [fn] and mux.strings("pins") == cfg.strings("pins")
                    == [f"gpio{pin+lane}"] and cfg.cells("drive-strength") == [2]
                    and cfg.properties.get("bias-pull-up") == b"", "wrong accessory I2C pads")
    paths.append(t.get("/__symbols__").strings("L9B")[0])
    unmodified_routes(t, overlay, paths, checked)


THERMISTORS = (
    ("pmk8550_xo_therm", "xo-therm", 0x044),
    ("pm8550_msm_therm", "skin-msm-therm", 0x144),
    ("pm8550_cam_flash_therm", "cam-flash-therm", 0x145),
    ("pm8550_wlan_therm", "wlan-therm", 0x146),
    ("pm8550_pa_therm_1", "pa-therm-1", 0x147),
    ("pm8550_rear_tof_therm", "rear-tof-therm", 0x148),
    ("pm8550b_usb_therm", "usb-therm", 0x747),
    ("pm8550b_wls_therm", "wls-therm", 0x749),
)
PMK_PATH = "/qcom,pmk8550@0"
DIE_CHANNELS = (
    ("pmk8550", 0x003), ("pm8550", 0x103), ("pm8550b", 0x703),
    ("pm8550b_lite", 0x718), ("pm8550vs_c", 0x203), ("pm8550vs_d", 0x303),
    ("pm8550vs_e", 0x403), ("pm8550vs_g", 0x603), ("pm8550ve", 0x503),
)
VOLTAGE_CHANNELS = (
    ("pm8550_vph_pwr", 0x18e), ("pm8550b_vph_pwr", 0x78e), ("pm8550b_vbat_sns_qbg", 0x78f),
)


def thermistors(o):
    """Fixed ADC identities and thermal handles. Never infer a populated input."""
    for i, target in ((8, "spmi_bus"), (12, "thermal_zones"), (14, "thermal_zones")):
        o.external(f"/fragment@{i}", "target", target)
    node = fragment(8) + PMK_PATH
    pmk = o.get(node)
    path = node + "/vadc@9000"
    adc = o.get(path)
    require(pmk.strings("compatible") == ["qcom,spmi-pmic"] and pmk.cells("reg") == [0, 0]
            and adc.strings("compatible") == ["qcom,spmi-adc5-gen3"]
            and adc.cells("reg") == [0x9000, 0x9100] and adc.cells("#thermal-sensor-cells") == [1]
            and adc.strings("interrupt-names") == ["adc-sdam0", "adc-sdam1"]
            and adc.cells("interrupts") == [0, 0x90, 1, 1, 0, 0x91, 1, 1],
            "review NX729J ADC5 Gen3 SDAM")
    require(len({n.scalar("reg") for n in adc.children}) == len(adc.children) == 35,
            "unexpected or aliased ADC channel")
    for name, channel in DIE_CHANNELS:
        label = name + "_die_temp"
        n = o.get(path + "/" + label)
        require(n.strings("label") == [label] and n.cells("reg") == [channel]
                and n.cells("qcom,pre-scaling") == [1, 1]
                and set(n.properties) == {"label", "reg", "qcom,pre-scaling"},
                "review die temperature ADC input " + label)
    for label, channel in VOLTAGE_CHANNELS:
        n = o.get(path + "/" + label)
        require(n.strings("label") == [label] and n.cells("reg") == [channel]
                and n.cells("qcom,pre-scaling") == [1, 3]
                and set(n.properties) == {"label", "reg", "qcom,pre-scaling"},
                "review NX729J voltage ADC input " + label)
    for label, zone, channel in THERMISTORS:
        n = o.get(path + "/" + label)
        require(n.strings("label") == [label] and n.cells("reg") == [channel]
                and n.properties.get("qcom,ratiometric") == b"" and n.cells("qcom,hw-settle-time") == [200]
                and n.cells("qcom,pre-scaling") == [1, 1] and n.cells("qcom,adc-tm-type") == [1]
                and set(n.properties) == {"label", "reg", "qcom,ratiometric", "qcom,hw-settle-time",
                                          "qcom,pre-scaling", "qcom,adc-tm-type"},
                "review NX729J board thermistor " + zone)
        sensor = fragment(12) + "/" + zone
        o.local(sensor, "thermal-sensors", [path])
        require(o.get(sensor).cells("thermal-sensors")[1:] == [channel], "wrong thermistor mapping")
    require(not o.get(fragment(14) + "/xo-therm").properties, "review XO thermal overlay")


PMIC_ALARMS = ((0, "pm8550", 1, 0x0a, 0x103), (2, "pm8550b", 7, 0x0a, 0x703),
               (2, "pm8550b_lite", 7, 0x0c, 0x718))


def check_alarms(o):
    adc = fragment(8) + PMK_PATH + "/vadc@9000"
    for frag, name, sid, pid, chan in PMIC_ALARMS:
        o.external(f"/fragment@{frag}", "target", "spmi_bus")
        o.external(f"/fragment@{frag+1}", "target", "thermal_zones")
        dev = name.removesuffix("_lite")
        lite = "-lite" if pid==12 else ""
        base = fragment(frag)+f"/qcom,{dev}@{sid}"
        path = base+f"/{dev}-temp-alarm{lite}@{pid:x}00"
        n = o.get(path)
        require(o.get(base).cells("reg")==[sid,0] and n.cells("reg")==[pid<<8] and
                n.strings("compatible")==["qcom,spmi-temp-alarm"] and
                n.cells("interrupts")==[sid,pid,0,3] and n.cells("#thermal-sensor-cells")==[0] and
                n.strings("io-channel-names")==["thermal"] and n.cells("io-channels")[1:]==[chan],
                "review PMIC alarm "+name)
        o.local(path, "io-channels", [adc])
        require((name,chan) in DIE_CHANNELS, "unverified PMIC temperature source "+name)
        zone = fragment(frag+1)+"/"+name+"_tz"
        o.local(zone,"thermal-sensors",[path])
        require(len(o.get(zone).cells("thermal-sensors"))==1, "review alarm zone "+zone)


BCL_PATH = "/qcom,pm8550b@7/bcl@4700"
BCL_ZONES = ("pm8550b-ibat-lvl0", "pm8550b-ibat-lvl1")


def bcl_profile(o):
    # bcl_pmic5.ko uses a shared 5-A range selector. Check *both* BCLs
    # and reject added instances, calibration cells or changed scaling.
    paths = [fragment(0) + "/qcom,pm8550@1/bcl@4700", fragment(2) + BCL_PATH]
    require(sorted(p for p, n in o.nodes.items() if not p.startswith("/__")
                   and "qcom,bcl-v5" in n.strings("compatible")) == paths, "review BCL instances")
    for sid, path in zip((1, 7), paths):
        node = o.get(path)
        parent = o.get(path.rsplit("/", 1)[0])
        require(parent.strings("compatible") == ["qcom,spmi-pmic"] and parent.cells("reg") == [sid, 0]
                and parent.cells("#address-cells") == [1] and parent.cells("#size-cells") == [0]
                and node.cells("reg") == [0x4700, 0x100] and node.strings("compatible") == ["qcom,bcl-v5"]
                and node.cells("#thermal-sensor-cells") == [1]
                and node.properties.get("qcom,pmic7-threshold") == b""
                and set(node.properties) == {"compatible", "reg", "interrupts", "interrupt-names",
                                             "qcom,pmic7-threshold", "#thermal-sensor-cells", "phandle"}
                and node.cells("interrupts") == [sid, 0x47, 0, 0, sid, 0x47, 1, 0, sid, 0x47, 2, 0]
                and node.strings("interrupt-names") == ["bcl-lvl0", "bcl-lvl1", "bcl-lvl2"],
                "review BCL v5 revision, scaling or thresholds")
    o.external("/fragment@3", "target", "thermal_zones")
    for index, zone in enumerate(BCL_ZONES):
        path = fragment(3) + "/" + zone
        o.local(path, "thermal-sensors", paths[1:])
        require(o.get(path).cells("thermal-sensors")[1:] == [index], "review PM8550B IBAT sensor")


def check_overlay(root):
    for n in root.walk():
        require(not {"maximum-speed", "qcom,qmp-phy-reg-offset", "qcom,qmp-phy-init-seq", "dr_mode"}
                .intersection(n.properties), "review overlay USB speed, mode or QMP changes")
    o = Overlay(root)
    require(root.cells("qcom,board-id") == [0x10008, 0], "wrong board")
    require("qcom,kalama-mtp" in root.strings("compatible") and
            root.cells("qcom,msm-id") == [519, 0x20000, 519, 0x10000, 536, 0x20000, 536, 0x10000],
            "review NX729J sensor registry MTP selectors")
    led = fragment(70) + "/aw22xxx_led@6a"
    o.external("/fragment@70", "target", "qupv3_se0_i2c")
    for prop in ("irq-gpio", "interrupt-parent", "reset-gpio"):
        o.external(led, prop, "tlmm")
    require(o.get(led).cells("irq-gpio")[1:] == [15, 0x2002] and
            o.get(led).cells("interrupts") == [15, 0x2002] and
            o.get(led).cells("reset-gpio")[1:] == [14, 0] and o.get(led).cells("reg") == [0x6a],
            "review fan LED interrupt and reset")
    check_audio(o)
    check_accessories(o)
    thermistors(o)
    check_alarms(o)
    bcl_profile(o)
    for n, key in ((0, "spmi_bus"), (2, "spmi_bus"), (13, "soc"), (19, "eusb2_phy0"), (20, "usb0"), (21, "ucsi"),
                   (24, "soc"), (36, "soc"), (61, "soc"), (67, "tlmm"), (68, "pm_humu_l16"), (69, "spmi_bus")):
        o.external(f"/fragment@{n}", "target", key)
    # Check both GPIO providers, channel identity and the local PWM reference.
    pmic = fragment(0) + "/qcom,pm8550@1"
    gpio = pmic + "/pinctrl@8800"
    pin = gpio + "/fan_pwm/fan_pwm"
    speed = fragment(67) + "/fan_speed/fan_speed"
    node = fragment(69) + "/qcom,pm8550@1"
    fan = node + "/qcom,fan@ef00"
    require(o.get(pmic).cells("reg") == [1, 0] and o.get(gpio).cells("reg") == [0x8800]
            and o.get(gpio).cells("#gpio-cells") == [2], "wrong PM8550 GPIO")
    for tree in (pmic, node):
        pwm = o.get(tree + "/pwms@eb00")
        require(pwm.cells("reg") == [0xeb00] and pwm.cells("#pwm-cells") == [2]
                and pwm.strings("compatible") == ["qcom,pwm-lpg"], "wrong LPG3")
    require(o.get(pin).strings("pins") == ["gpio9"] and o.get(pin).strings("function") == ["func1"]
            and o.get(speed + "/mux").strings("pins") == ["gpio174"]
            and o.get(speed + "/mux").strings("function") == ["gpio"]
            and o.get(speed + "/config").strings("pins") == ["gpio174"]
            and o.get(speed + "/config").cells("drive-strength") == [16], "wrong fan pin state")
    o.local(fan, "pinctrl-0", [speed, pin])
    o.local(fan, "fan,pwm-gpio", [gpio])
    o.local(fan + "/fan", "pwms", [node + "/pwms@eb00"])
    o.external(fan, "fan,avdd-supply", "pm_humu_l16")
    # qti-ocp-notifier.c encodes SID:PID, not an RPMh vote address.
    ocp = fragment(13) + "/regulator-ocp-notifier"
    require(o.get(ocp).strings("compatible") == ["qcom,regulator-ocp-notifier"], "unknown OCP table")
    for pid, label in ((0x1c5, "L5B"), (0x1c9, "L9B"), (0x1cf, "L15B"), (0x1d0, "L16B"), (0x5c3, "L3F")):
        o.external(ocp, f"periph-{pid:03x}-supply", label)
    o.external(fan, "fan,speed-gpio", "tlmm")
    f = o.get(fan)
    require(f.cells("fan,pwm-gpio")[1:] == [9, 0] and f.cells("fan,speed-gpio")[1:] == [174, 0]
            and f.strings("compatible") == ["soc,fan"] and f.cells("fan,voltage") == [3312000]
            and o.get(fragment(68)).cells("regulator-max-microvolt") == [3312000]
            and o.get(fan + "/fan").cells("pwms")[1:] == [0, 1000000], "wrong fan supply, pins or PWM")
    # Trace the HS repeater and both directions of the role-switch graph.
    pm7 = fragment(2) + "/qcom,pm8550b@7"
    repeater = pm7 + "/qcom,eusb2-repeater@fd00"
    o.external(repeater, "vdd18-supply", "pm_humu_l15")
    o.external(repeater, "vdd3-supply", "pm_humu_l5")
    require(o.get(pm7).cells("reg") == [7, 0] and o.get(repeater).cells("reg") == [0xfd00]
            and o.get(repeater).cells("qcom,param-override-seq") == [10, 0x51, 3, 0x54, 4, 0x57],
            "wrong PM8550B repeater or tuning")
    for key in ("usb-repeater", "dummy-supply"):
        o.local(fragment(19), key, [repeater])
    controller, connector = fragment(20) + "/port/endpoint", fragment(21) + "/connector/port/endpoint"
    require(o.get(fragment(20)).properties.get("usb-role-switch") == b"", "no USB role switch")
    o.local(controller, "remote-endpoint", [connector])
    o.local(connector, "remote-endpoint", [controller])
    switch = fragment(61) + "/nubia_usb_switch_dp_gpio_ctrl"
    for key, number, flag in (("en", 90, 1), ("mode", 91, 0)):
        k = f"qcom,switch-{key}"
        o.external(switch, k + "-gpio", "tlmm")
        require(o.get(switch).cells(k + "-gpio")[1:] == [number, 0]
                and o.get(switch).cells(k + "-flag") == [flag], "changed DP switch")
    for i in (24, 36):
        name = fragment(i) + "/qcom,dp_display@ae90000"
        dp = o.get(name)
        require(dp.cells("reg")[:2] == [0xae90000, 0xfc] and dp.cells("qcom,phy-version") == [0x600]
                and dp.cells("qcom,max-pclk-frequency-khz") == [675000]
                and dp.cells("qcom,altmode-dev")[1:] == [0], "invalid DPTX0 or port")
        for j in range(10):
            require(dp.properties.get(f"qcom,aux-cfg{j}-settings") == AUX[2*j:2*j+2], "DP AUX mismatch")
        for prop, label in (("dp_phy_gdsc-supply", "gcc_usb3_phy_gdsc"), ("vdd_mx-supply", "VDD_MXA_LEVEL"),
                            ("vdda_usb-0p9-supply", "L1E"), ("vdda-0p9-supply", "L3F"), ("vdda-1p2-supply", "L3E"),
                            ("usb-controller", "usb0"), ("usb-phy", "usb_qmp_dp_phy"),
                            ("qcom,altmode-dev", "altmode"), ("qcom,dp-aux-switch", "fsa4480")):
            o.external(name, prop, label)
        clocks = ("dispcc", "rpmhcc", "tcsrcc", "gcc", "dispcc", "dispcc",
                  "dispcc", "dispcc", None, "dispcc", "dispcc", "dispcc")
        require(dp.cells("clocks")[1::2] == [12, 0, 5, 165, 15, 16, 18, 20, 1, 22, 19, 21], "DP clock ids")
        for j, label in enumerate(clocks):
            if label:
                o.external(name, "clocks", label, 8 * j)
        o.points(dp, "clocks", dp, 16)
        supplies = {}
        for child in dp.walk():
            if "qcom,supply-name" in child.properties:
                key, = child.strings("qcom,supply-name")
                require(key not in supplies, "duplicate DP supply")
                supplies[key] = [child.scalar("qcom,supply-" + part)
                                 for part in ("min-voltage", "max-voltage", "enable-load")]
        require(supplies == {"vdda-1p2": [1200000, 1200000, 30100], "vdda-0p9": [912000, 912000, 115000],
                             "vdda_usb-0p9": [880000, 880000, 323000], "vdd_mx": [384, 65535, 0]},
                "DP supply requests differ")
    return o


def unmodified_routes(t, overlay, prefixes, checked=()):
    # Resolve external fixups by target *path*. A differently named alias,
    # or a new child in a fragment aimed at /soc, can change the same mux.
    # This is a conservative check for selected routes, not an overlay engine.
    for path, node in overlay.nodes.items():
        if not path.startswith("/fragment@") or "/" in path[1:]:
            continue
        symbol = overlay.refs.get((path, "target", 0))
        require(symbol and node.cells("target") == [UNKNOWN] and "target-path" not in node.properties,
                "review unresolvable fragment")
        targets = t.get("/__symbols__").strings(symbol)
        # Two of the seven base variants have no camera CCI. Only
        # ignore the two matching, camera-only fragments on those bases.
        if not targets and (path, symbol) in (("/fragment@48", "cam_cci0"), ("/fragment@49", "cam_cci1")):
            camera = overlay.nodes[path + "/__overlay__"]
            require(not camera.properties and camera.children and all(
                child.strings("compatible") in (["qcom,cam-sensor"], ["qcom,eeprom"], ["qcom,actuator"])
                and not child.children for child in camera.children), "non-camera CCI fragment")
            continue
        require(len(targets) == 1 and targets[0] in t.nodes, "unresolved base target")
        if (path, symbol, targets[0]) in checked:
            continue
        anchor = path + "/__overlay__"
        for child in overlay.nodes:
            if child == anchor or child.startswith(anchor + "/"):
                name = targets[0].rstrip("/") + child[len(anchor):]
                require(not any(name == prefix or name.startswith(prefix + "/") for prefix in prefixes),
                        "review overlay of " + name)


def check_bluetooth(t, overlay):
    wrapper = "/soc/qcom,qupv3_2_geni_se@8c0000"
    pinroot = "/soc/pinctrl@f000000/qupv3_se14_4uart_pins"
    bpath, wpath = "/soc/bt-qca-converged", "/soc/qcom,cnss-qca-converged"
    group = t.get(wrapper)
    uart = t.get(wrapper + "/qcom,qup_uart@898000")
    require(t.symbol("qupv3_2") is group and t.symbol("qupv3_se14_4uart") is uart
            and group.strings("compatible") == ["qcom,geni-se-qup"]
            and group.cells("reg") == [0x8c0000, 0x2000]
            and [n for n in group.children if n.enabled()] == [uart], "unexpected QUP2 client")
    gcc, tlmm = t.symbol("gcc").scalar("phandle"), t.symbol("tlmm").scalar("phandle")
    require(group.cells("iommus") == [t.symbol("apps_smmu").scalar("phandle"), 0x423, 0]
            and group.cells("qcom,iommu-geometry") == group.cells("qcom,iommu-dma-addr-pool")
            == [0x40000000, 0x10000000] and group.properties.get("dma-coherent") == b""
            and group.strings("qcom,iommu-dma") == ["fastmap"]
            and group.strings("clock-names") == ["m-ahb", "s-ahb"]
            and group.cells("clocks") == [gcc, 129, gcc, 130], "wrong QUP2 translation or clock")
    require(uart.strings("compatible") == ["qcom,msm-geni-serial-hs"]
            and uart.cells("reg") == [0x898000, 0x4000] and uart.cells("clocks") == [gcc, 123]
            and uart.cells("interrupts-extended") == [t.symbol("intc").scalar("phandle"), 0, 461, 4, tlmm, 79, 4]
            and uart.cells("qcom,wakeup-byte") == [0xfd]
            and uart.strings("pinctrl-names") == ["default", "active", "sleep", "shutdown"],
            "wrong UART14, serial IRQ or RX wake")
    for state in range(4):
        refs = uart.cells(f"pinctrl-{state}")
        require(len(refs) == 4, "wrong UART14 pin count")
        for i, signal in enumerate(("cts", "rts", "tx", "rx")):
            active = state == 1 or (state == 2 and i < 3)
            group_path = pinroot + "/qupv3_se14_" + ("" if active else "default_") + signal
            mux, cfg = t.get(group_path + "/mux"), t.get(group_path + "/config")
            bias = ("disable", "pull-down", "pull-up", "disable" if active else "pull-down")[i]
            require(t.handles.get(refs[i]) is t.get(group_path)
                    and mux.strings("pins") == cfg.strings("pins") == [f"gpio{76+i}"]
                    and mux.strings("function") == ([f"qup2_se6_l{i}"] if active else ["gpio"])
                    and cfg.cells("drive-strength") == [2] and cfg.properties.get(f"bias-{bias}") == b""
                    and set(cfg.properties) == {"pins", "drive-strength", f"bias-{bias}"},
                    "wrong UART14 pin state")
    bt, wlan = t.get(bpath + "/bt_kiwi"), t.get(wpath + "/chip_cfg@1")
    require(t.symbol("bluetooth") is bt.parent and bt.strings("compatible") == ["qcom,kiwi"]
            and wlan.cells("supported-ids") == [0x1107], "expected WCN7850 pair")
    for gpio, bt_key, wlan_key in ((80, "qcom,wl-reset-gpio", "wlan-en-gpio"),
                                   (81, "qcom,bt-reset-gpio", "qcom,bt-en-gpio"),
                                   (82, "qcom,bt-sw-ctrl-gpio", "qcom,sw-ctrl-gpio")):
        require(bt.cells(bt_key) == wlan.cells(wlan_key) == [tlmm, gpio, 0], "radio pin mismatch")
    require(bt.parent.cells("qcom,wlan-sw-ctrl-gpio") == wlan.parent.cells("qcom,wlan-sw-ctrl-gpio")
            == [tlmm, 83, 0], "wrong WLAN control")
    t.points(bt, "pinctrl-0", t.symbol("bt_en_sleep"))
    sleep = "/soc/pinctrl@f000000/bt_en_sleep"
    cfg = t.get(sleep + "/config")
    require(t.symbol("bt_en_sleep") is t.get(sleep) and t.get(sleep + "/mux").strings("function") == ["gpio"]
            and t.get(sleep + "/mux").strings("pins") == cfg.strings("pins") == ["gpio81"]
            and cfg.cells("drive-strength") == [2] and cfg.properties.get("bias-pull-down") == b""
            and cfg.properties.get("output-low") == b"" and "output-high" not in cfg.properties, "wrong BT_EN rest")
    # The RFA index is reversed in the two consumers. Compare phandles
    # and per-consumer declarations. These are not interchangeable with
    # the PDC up/down values, nor are they instructions to reprogram RPMh.
    for b, w, label, uv in (("18-aon", "-io", "L15B", 1800000), ("-dig", "-dig", "S4E", 950000),
                            ("-aon", "-dig", "S4E", 950000), ("-rfaOp8", "-dig", "S4E", 950000),
                            ("-rfa1", "-rfa2", "S4G", 1350000), ("-rfa2", "-rfa1", "S6G", 1900000)):
        rail = t.symbol(label)
        t.points(bt, f"qcom,bt-vdd{b}-supply", rail)
        t.points(wlan, f"vdd-wlan{w}-supply", rail)
        require(bt.cells(f"qcom,bt-vdd{b}-config") == [uv, uv, 0, 1]
                and wlan.cells(f"qcom,vdd-wlan{w}-config") == [uv, uv, 0, 0, 1]
                and rail.scalar("regulator-min-microvolt") <= uv <= rail.scalar("regulator-max-microvolt"),
                "wrong shared radio rail declaration")
    # DTBO14 enables another SE on this wrapper. Its GPI DMA uses
    # a distinct SID. Never take ownership of the whole QUP2 block.
    i2c = wrapper + "/i2c@880000"
    se8 = t.nodes.get(i2c)
    gpi = t.symbol("gpi_dma2")
    h = gpi.scalar("phandle")
    require(se8 and not se8.enabled() and se8.parent is group and se8.cells("reg") == [0x880000, 0x4000]
            and se8.strings("compatible") == ["qcom,i2c-geni"] and se8.cells("clocks") == [gcc, 111]
            and se8.cells("dmas") == [h, 0, 0, 3, 64, 2, h, 1, 0, 3, 64, 2]
            and gpi is t.get("/soc/qcom,gpi-dma@800000")
            and gpi.cells("iommus") == [t.symbol("apps_smmu").scalar("phandle"), 0x436, 0],
            "wrong QUP2 SE0 or GPI2 DMA")
    check_trigger(overlay, 0)
    unmodified_routes(t, overlay, (wrapper, pinroot, sleep, bpath, wpath, "/soc/qcom,gpi-dma@800000"),
                      (("/fragment@76", "qupv3_se8_i2c", i2c),))


TSENS = (
    ("aoss-0", *(f"cpuss-{i}" for i in range(4)), *(f"cpu-1-{i}" for i in range(11))),
    ("aoss-1", *(f"cpu-0-{i}" for i in range(3)), *(f"nspss-{i}" for i in range(4)),
     "video", "ddr", *(f"mdmss-{i}" for i in range(4)), "camera-0", "camera-1"),
    ("aoss-2", *(f"gpuss-{i}" for i in range(8))),
)


def thermal_routes(t, overlay):
    # Check the actual hardware index, not a zone's position in the tree.
    # The three sensor banks are 16, 16 and 9. No PMIC ADC or trip writes.
    paths = []
    for bank, zones in enumerate(TSENS):
        tm, srot = 0xc271000 + bank * 0x1000, 0xc222000 + bank * 0x1000
        path = f"/soc/tsens{bank}@{tm:x}"
        c = t.get(path)
        paths.append(path)
        require(c.strings("compatible") == ["qcom,tsens-v2"] and
                c.cells("reg") == [tm, 0x1ff, srot, 0x1ff] and
                c.scalar("#qcom,sensors") == len(zones) and c.scalar("#thermal-sensor-cells") == 1,
                "review TSENS bank")
        for slot, name in enumerate(zones):
            zone = "/soc/thermal-zones/" + name
            paths.append(zone)
            require(t.get(zone).cells("thermal-sensors") == [c.scalar("phandle"), slot],
                    "review thermal zone " + name)
    unmodified_routes(t, overlay, paths)


def sensor_routes(t, overlay):
    pdc_path = "/soc/interrupt-controller@b220000"
    pdc = t.get(pdc_path)
    require(pdc.strings("compatible") == ["qcom,kalama-pdc", "qcom,pdc"] and
            pdc.cells("reg") == [0xb220000, 0x30000, 0x174000f0, 0x64] and
            pdc.cells("qcom,pdc-ranges")[:3] == [0, 480, 94] and
            "qcom,scm-spi-cfg" not in pdc.properties, "review watchdog PDC and SPI routes")
    smem_path, area_path = "/soc/qcom,smem", "/reserved-memory/smem_region@81d00000"
    lock_path, syscon_path = "/soc/hwlock", "/soc/syscon@1f40000"
    smem, area = t.get(smem_path), t.get(area_path)
    lock, syscon = t.get(lock_path), t.get(syscon_path)
    require(smem.strings("compatible") == ["qcom,smem"] and
            smem.cells("memory-region") == [area.scalar("phandle")] and
            area.cells("reg") == [0, 0x81d00000, 0, 0x200000] and
            area.properties.get("no-map") == b"" and "reusable" not in area.properties and
            smem.cells("hwlocks") == [lock.scalar("phandle"), 3] and
            lock.strings("compatible") == ["qcom,tcsr-mutex"] and lock.cells("#hwlock-cells") == [1] and
            lock.cells("syscon") == [syscon.scalar("phandle"), 0, 0x1000] and
            syscon.strings("compatible") == ["syscon"] and syscon.cells("reg") == [0x1f40000, 0x20000],
            "review SMEM reservation and ownership")
    rpc = t.get("/soc/qcom,msm_fastrpc")
    channel = t.get("/soc/remoteproc-adsp@03000000/glink-edge/qcom,msm_fastrpc_rpmsg")
    require("qcom,fastrpc-adsp-sensors-pdr" in rpc.properties and
            channel.strings("qcom,glink-channels") == ["fastrpcglink-apps-dsp"] and
            channel.cells("qcom,intents") == [100, 64], "review ADSP sensor domain")
    handle = t.symbol("apps_smmu").scalar("phandle")
    for i in range(5):
        cb = t.get(f"/soc/qcom,msm_fastrpc/qcom,msm_fastrpc_compute_cb{10+i}")
        require(cb.strings("compatible") == ["qcom,msm-fastrpc-compute-cb"] and
                cb.strings("label") == ["adsprpc-smd"] and
                cb.cells("iommus") == [handle, 0x1003+i, 0x80, handle, 0x1063+i, 0] and
                cb.cells("qcom,iommu-dma-addr-pool") == [0x60000000, 0x98000000] and
                cb.strings("qcom,iommu-faults") == ["stall-disable", "HUPCF"] and
                "qcom,secure-context-bank" not in cb.properties and "dma-noncoherent" not in cb.properties and
                cb.properties.get("dma-coherent") == b"", "review ADSP FastRPC context")
    unmodified_routes(t, overlay, [pdc_path, smem_path, area_path, lock_path, syscon_path,
                                   "/soc/qcom,msm_fastrpc",
                                   "/soc/remoteproc-adsp@03000000/glink-edge/qcom,msm_fastrpc_rpmsg"])


def epss_routes(t, overlay):
    path = "/soc/qcom,cpufreq-hw"
    hw = t.symbol("cpufreq_hw")
    require(hw is t.get(path) and hw.enabled() and hw.strings("compatible") == ["qcom,cpufreq-epss"]
            and hw.cells("reg") == [0x17d91000, 0x1000, 0x17d92000, 0x1000, 0x17d93000, 0x1000]
            and hw.strings("reg-names") == [f"freq-domain{i}" for i in range(3)]
            and hw.strings("clock-names") == ["xo", "alternate"]
            and hw.cells("clocks") == t.symbol("rpmhcc").cells("phandle") + [0]
                                     + t.symbol("gcc").cells("phandle") + [24]
            and hw.cells("#freq-domain-cells") == [1]
            and hw.cells("interrupts") == [0, 30, 4, 0, 31, 4, 0, 19, 4], "unexpected CPU frequency controller")
    names = [f"/cpus/cpu@{i*256:x}" for i in range(8)]
    require(set(names) == {p for p in t.nodes if p.startswith("/cpus/cpu@") and p.count("/") == 2},
            "unexpected CPU count")
    for i, domain in enumerate((0, 0, 0, 1, 1, 1, 1, 2)):
        node = t.get(names[i])
        require(node is t.symbol(f"CPU{i}") and node.enabled()
                and node.cells("qcom,freq-domain") == hw.cells("phandle") + [domain],
                "unexpected CPU frequency domain")
    unmodified_routes(t, overlay, [path, *names])


def check_base(root, overlay, qmp=None):
    t = Tree(root)
    sensor_routes(t, overlay)
    thermal_routes(t, overlay)
    epss_routes(t, overlay)
    require(root.strings("compatible") in (["qcom,kalama"], ["qcom,kalamap"]), "not Kalama")
    for label in ("soc", "spmi_bus", "tlmm", "usb0", "apps_smmu", "eusb2_phy0", "usb_qmp_dp_phy",
                  "altmode", "ucsi", "fsa4480", "gcc_usb3_phy_gdsc", "VDD_MXA_LEVEL",
                  "dispcc", "rpmhcc", "tcsrcc", "gcc", *RAILS):
        t.symbol(label)
    require(t.symbol("soc") is t.get("/soc") and t.symbol("tlmm") is t.get("/soc/pinctrl@f000000")
            and t.symbol("spmi_bus") is t.get("/soc/qcom,spmi@c42d000"), "unexpected bus or TLMM")
    controller = t.symbol("spmi_bus")
    require(t.symbol("thermal_zones") is t.get("/soc/thermal-zones")
            and controller.strings("compatible") == ["qcom,spmi-pmic-arb"]
            and controller.cells("qcom,ee") == controller.cells("qcom,bus-id") == [0]
            and controller.strings("reg-names") == ["cnfg", "core", "chnls", "obsrvr", "intr"]
            and controller.cells("reg") == [0xc42d000, 0x4000, 0xc400000, 0x3000, 0xc500000,
                                             0x400000, 0xc440000, 0x80000, 0xc4c0000, 0x10000]
            and not controller.children, "review SPMI ownership or apertures")
    spmi, zones = "/soc/qcom,spmi@c42d000", "/soc/thermal-zones"
    unmodified_routes(t, overlay, [spmi + BCL_PATH, spmi + "/qcom,pm8550@1/bcl@4700",
                                   *[zones + "/" + zone for zone in BCL_ZONES]],
                      (("/fragment@0", "spmi_bus", spmi), ("/fragment@2", "spmi_bus", spmi),
                       ("/fragment@3", "thermal_zones", zones)))
    unmodified_routes(t, overlay, [spmi+PMK_PATH] + [zones+"/"+z for _, z, _ in THERMISTORS],
                      (("/fragment@8", "spmi_bus", spmi), ("/fragment@12", "thermal_zones", zones),
                       ("/fragment@14", "thermal_zones", zones)))
    check_bluetooth(t, overlay)
    accessory_routes(t, overlay)
    require(t.symbol("lpass_cdc") is t.get("/soc/spf_core_platform/lpass-cdc") and t.symbol("BOB1").enabled(),
            "wrong codec provider")
    for state, level in (("active", "high"), ("sleep", "low")):
        key = "wcd938x_reset_" + state
        path = "/soc/pinctrl@f000000/" + key
        mux, cfg = t.get(path + "/mux"), t.get(path + "/config")
        require(t.symbol(key) is t.get(path) and mux.strings("function") == ["gpio"]
                and cfg.strings("pins") == mux.strings("pins") == ["gpio108"]
                and cfg.cells("drive-strength") == [16] and cfg.properties.get("output-" + level) == b""
                and len({"output-low", "output-high"} & cfg.properties.keys()) == 1, "wrong WCD reset")
    g = t.get("/soc/qcom,pmic_glink")
    require(g.strings("qcom,pmic-glink-channel") == ["PMIC_RTR_ADSP_APPS"]
            and g.strings("qcom,subsys-name") == ["lpass"]
            and g.strings("qcom,protection-domain") == ["tms/servreg", "msm/adsp/charger_pd"],
            "wrong PMIC service")
    for key in ("ucsi", "altmode"):
        require(t.symbol(key).parent is g and t.symbol(key).strings("compatible") == [f"qcom,{key}-glink"],
                f"wrong PMIC {key} channel")
    for key, (resource, low, high) in RAILS.items():
        n = t.symbol(key)
        require(n.parent.strings("qcom,resource-name") == [resource]
                and n.cells("regulator-min-microvolt") == [low]
                and n.cells("regulator-max-microvolt") == [high], f"wrong {resource} voltage")
    for i in (5, 15, 16):
        require(t.symbol(f"L{i}B") is t.symbol(f"pm_humu_l{i}"), "PM8550 OCP alias mismatch")
    require(t.symbol("L16B").parent.strings("qcom,regulator-type") == ["pmic5-ldo"], "wrong L16B type")
    radio = t.get("/soc/qcom,qupv3_i2c_geni_se@9c0000/i2c@988000/nq@64")
    t.points(radio, "vdd-supply", t.symbol("pm_humu_l16"))
    t.points(radio, "vio-supply", t.symbol("pm_humu_l15"))
    t.points(radio, "fmint-gpio", t.symbol("tlmm"))
    require(radio.cells("fmint-gpio")[1:] == [15, 0] and
            radio.cells("rtc6226,vio-supply-voltage") == [1800000, 1800000],
            "review shared TLMM GPIO15 or FM IO supply")
    require(radio.strings("compatible") == ["rtc6226"] and radio.cells("reg") == [0x64]
            and radio.cells("rtc6226,vdd-supply-voltage") == [2800000, 2800000]
            and t.symbol("fsa4480").parent is radio.parent and t.symbol("fsa4480").cells("reg") == [0x42],
            "review L16B consumer or FSA4480")
    hs, ss = t.symbol("eusb2_phy0"), t.symbol("usb_qmp_dp_phy")
    require(hs.cells("reg")[:1] == [0x88e3000] and ss.cells("reg") == [0x88e8000, 0x3000], "USB PHY range")
    for phy, prop, label in ((hs, "vdd-supply", "L1E"), (hs, "vdda12-supply", "L3E"),
                             (ss, "vdd-supply", "L3F"), (ss, "core-supply", "L3E"),
                             (ss, "usb3_dp_phy_gdsc-supply", "gcc_usb3_phy_gdsc")):
        t.points(phy, prop, t.symbol(label))
    usb = t.get("/soc/ssusb@a600000/dwc3@a600000")
    require(usb.strings("maximum-speed") == ["super-speed-plus"] and
            usb.parent.cells("qcom,core-clk-rate") == [200000000] and
            usb.parent.cells("qcom,core-clk-rate-hs") == [66666667], "wrong USB speeds or clocks")
    require(usb.parent is t.symbol("usb0") and usb.cells("reg") == [0xa600000, 0xd93c]
            and usb.cells("interrupts") == [0, 133, 4] and usb.cells("iommus")[1:] == [0x40, 0]
            and usb.cells("qcom,iommu-dma-addr-pool") == [0x90000000, 0x60000000]
            and usb.strings("dr_mode") == ["otg"] and usb.properties.get("dma-coherent") == b""
            and usb.properties.get("usb-role-switch") == b"", "wrong DWC3 role, IRQ or DMA")
    t.points(usb, "iommus", t.symbol("apps_smmu"))
    t.points(usb, "usb-phy", hs)
    t.points(usb, "usb-phy", ss, 1)
    # Find later fragments touching the shared rail or the radio. Require
    # a fresh review rather than assuming status from the base alone.
    for (path, key, _), label in overlay.refs.items():
        if key != "target":
            continue
        # Other overlays legitimately enable controllers that are
        # disabled in this base. Compare only our consumer paths here.
        targets = t.get("/__symbols__").strings(label)
        if any(t.nodes.get(name) is radio or t.nodes.get(name) is radio.parent or
               (t.nodes.get(name) is t.symbol("pm_humu_l16") and path != "/fragment@68")
               for name in targets):
            raise ValueError("review overlay of the shared L16B consumer")
    return check_qmp(ss, qmp)


def check(boot, table, qmp=None):
    selected = []
    count = 0
    for i, tree in enumerate(overlays(table)):
        count += 1
        compatible = {key for n in tree.walk() for key in n.strings("compatible")}
        if {"soc,fan", "nubia,usb_switch_dp"} & compatible:
            require({"soc,fan", "nubia,usb_switch_dp"} <= compatible, "split fan and DP overlays")
            selected.append((i, tree))
    require(len(selected) == 1, "expected one NX729J overlay")
    index, tree = selected[0]
    overlay = check_overlay(tree)
    n, order = 0, None
    for n, base in enumerate(DT["base_trees"](boot), 1):
        try:
            order = check_base(base, overlay, qmp)
        except (Error, ValueError) as exc:
            raise ValueError(f"base DTB {n}: {exc}") from exc
    require(n > 0, "no base DTBs")
    return {"base_dtbs": n, "dtbo_count": count, "nx729j_index": index,
            "overlays_applied": False, "runtime_checked": False,
            "epss": {"cpus": [3, 4, 1], "base": ["17d91000", "17d92000", "17d93000"],
                     "clock_names": ["xo", "alternate"], "frequency_sampled": False},
            "audio": {"rx_id": "240217010d00", "tx_id": "230217010d00", "reset": 108,
                      "rx_master_ports": [1, 2, 3, 4, 5], "tx_master_ports": [2, 2, 3, 4],
                      "tfa_i2c": ["34", "35"], "motor_i2c": "5a", "amp_revision": None},
            "bluetooth": {"base": "0x898000", "intid": 493, "wake_gpio": 79, "wake_byte": "fd",
                          "qup2_sid": "0x423", "dma_pool": ["0x40000000", "0x10000000"],
                          "serial_gpio": [76, 77, 78, 79], "bt_en": 81, "bt_sw_ctrl": 82,
                          "shared_rails": ["L15B", "S4E", "S4G", "S6G"], "dma_ownership_checked": False},
            "qup2_peer": {"i2c_base": "0x880000", "gpi_dma_sid": "0x436", "sar_address": "0x12",
                          "sar_irq_gpio": 62, "overlay_fragment": 76},
            "accessories": {"shoulder_sar": [1, 0], "shoulder_irq": [62, 63], "supply": "ldob9",
                            "shoulder_buses": ["0x880000", "0x98c000"], "motor_buses": ["0x994000", "0x990000"],
                            "sda_scl": [[56, 57], [22, 23], [6, 7], [4, 5]], "motor_irq": [9, 8],
                            "motor_reset": [61, 60], "motor_bus_hz": 1000000, "shared_tfa_hub": 4},
            "fan": {"tach_gpio": 174, "pm8550_gpio": 9, "lpg": 3, "fan_uv": 3312000,
                    "rtc6226_uv": 2800000, "shared": "ldob16", "ocp_ppid": "1d0", "raise_voltage": False,
                    "led_and_fm_irq": 15, "fm_vio": "ldob15"},
            "socinfo": {"smem_base": "0x81d00000", "bytes": 0x200000, "hwlock": 3, "sampled": False},
            "pmic_alarms": {name:{"ppid":f"{sid:x}{pid:02x}", "adc":f"{chan:03x}"}
                            for _,name,sid,pid,chan in PMIC_ALARMS},
            "bcl": {"pm8550b_ppid": "747", "ibat_channels": [0, 1], "pmic7_threshold": True,
                    "qg_5a": False, "ccm": False, "nvmem_scale": False, "sampled": False},
            "sensor_rpc": {"mtp_soc_ids": [519, 536], "contexts": [10, 11, 12, 13, 14],
                           "sid_low_nibbles": [3, 4, 5, 6, 7],
                           "iova_pool": ["0x60000000", "0x98000000"], "mapping_confirmed": False},
            "thermistors": {"sdam": ["090", "091"], "hw_settle_us": 200, "hardware_sampled": False,
                            "channels": {zone: f"{channel:03x}" for _, zone, channel in THERMISTORS}},
            "die_adc": {"channels": {name: f"{channel:03x}" for name, channel in DIE_CHANNELS},
                        "calibration": "absolute", "prescale": [1, 1], "hardware_sampled": False},
            "voltage_adc": {"channels": {name: f"{channel:03x}" for name, channel in VOLTAGE_CHANNELS},
                            "calibration": "absolute", "prescale": [1, 3], "hardware_sampled": False,
                            "pack_voltage_verified": False},
            "thermal": {"banks": list(map(len, TSENS)), "zones": sum(map(len, TSENS)),
                        "direct_cpu0": [1, 1], "ddr": [1, 9], "hardware_sampled": False},
            "usb": {"sid": 64, "intid": 165, "role": "ucsi", "repeater": [10, 3, 4],
                    "maximum_speed": "super-speed-plus", "negotiated_mbps": None, "qmp_entries": 165,
                    "qmp_checked_against_header": qmp is not None, "qmp_same_order": order,
                    "iova_pool": ["0x90000000", "0x60000000"]},
            "dp": {"switch": [90, 91], "port": 0, "max_pixel_khz": 675000, "aux_cfg": AUX.hex()}}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("directory")
    p.add_argument("--modules-load")
    p.add_argument("--sensors", action="store_true", help="also check vendor_a profiles, listeners (lz4) and modem.img service declarations")
    p.add_argument("--accessories", action="store_true", help="check paired AW96205 files, motor tables and TFA indexes (lz4)")
    p.add_argument("--drivers", action="store_true", help="check vendor_boot module identities and ADC7 table (lz4)")
    p.add_argument("--qmp-header", help="pinned QcomQmpUsb3.h or the Linux 6.18.66 generated equivalent")
    args = p.parse_args()
    try:
        root = ROM["local_path"](args.directory)
        checked = ROM["checked"]
        require(checked(root, directory=True), "missing directory")
        if checked(root / "images", directory=True):
            root /= "images"
        require(all(checked(root / name) for name in ("vendor_boot.img", "dtbo.img")), "missing images")
        qmp = None
        if args.qmp_header:
            path = ROM["local_path"](args.qmp_header)
            require(checked(path), "expected a local QMP header")
            with path.open("rb") as stream:
                qmp = qmp_header(stream.read(8192))
        with (root / "vendor_boot.img").open("rb") as boot, (root / "dtbo.img").open("rb") as table:
            result = check(boot, table, qmp)
        if args.sensors or args.accessories:
            require(checked(root / "super.img"), "missing local super.img")
            vendor = runpy.run_path(str(Path(__file__).with_name("nx729j_vendor.py")))
        if args.accessories:
            result["accessory_profiles"] = vendor["parse_accessories"](vendor["accessory_files"](root / "super.img"))
        if args.drivers:
            ramdisk = runpy.run_path(str(Path(__file__).with_name("nx729j_ramdisk.py")))
            result["driver_profiles"] = ramdisk["audit"](root / "vendor_boot.img")
        if args.sensors:
            require(checked(root / "modem.img"), "missing local modem.img")
            result["sensor_profiles"] = vendor["audit_images"](root / "super.img", root / "modem.img")
        if args.modules_load:
            path = ROM["local_path"](args.modules_load)
            require(path.name == "modules.load" and checked(path), "expected local modules.load")
            with path.open("rb") as stream:
                result["load_entries"] = manifest(stream.read((1 << 20) + 1))
    except (OSError, Error, UnicodeError, RecursionError, struct.error):
        p.error("unreadable image, malformed FDT or module list")
    except ValueError as exc:
        p.error(str(exc))
    print(json.dumps(result, sort_keys=True, indent=2))


if __name__ == "__main__":
    main()
