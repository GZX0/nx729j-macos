"""Offline board comparison including negative fixtures. No phone or write access."""
import io
import os
from pathlib import Path
import runpy
import struct
import sys
import unittest


ROOT = Path(__file__).resolve().parents[1]
CORE = Path(os.environ.get("UNIXNU_ROOT", ROOT.parent / "UniXNU"))
if not (CORE / "scripts/unixnu/devicetree.py").is_file():
    raise unittest.SkipTest("requires the UniXNU device tree parser")
saved = sys.path[:]
try:
    wire = runpy.run_path(str(ROOT / "scripts/nx729j-io-wiring.py"))
    F = runpy.run_path(str(ROOT / "tests/test_nx729j_adsp_irqs.py"))
finally:
    sys.path[:] = saved
IMAGES = Path(os.environ["NX729J_ADSP_MODEM"]).parent if "NX729J_ADSP_MODEM" in os.environ else None
QMP = Path(os.environ.get("NX729J_DWC3", ROOT / "drivers/QcomDwc3/QcomDwc3.cpp")).with_name("QcomQmpUsb3.h")


def props(*values):
    return struct.pack(f">{len(values)}I", *values)


def make_table(*entries):
    pos = 32 * (1 + len(entries))
    rows = b""
    for entry in entries:
        rows += props(len(entry), pos, 0, 0, 0, 0, 0, 0)
        pos += len(entry)
    return props(0xd7b7ab1e, pos, 32, 32, len(entries), 32, 4096, 0) + rows + b"".join(entries)


class Table(unittest.TestCase):
    def test_bounds(self):
        raw = make_table(F["tree"](), F["tree"]())
        parse = lambda data: list(wire["overlays"](io.BytesIO(data)))
        self.assertEqual(len(parse(raw)), 2)
        for offset, value in ((0, 0), (4, 32), (8, 0), (12, 0), (16, 100000),
                              (28, 1), (32, 4), (36, 0), (68, 96), (96, 0), (100, 40)):
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                parse(raw[:offset] + props(value) + raw[offset + 4:])
        for data in (raw[:16], raw[:-1], make_table()):
            with self.assertRaises(ValueError):
                parse(data)
        with self.assertRaisesRegex(ValueError, "NX729J overlay"):
            wire["check"](None, io.BytesIO(raw))

    def test_exact_module_names(self):
        names = wire["MODULES"]
        data = "\n".join("/vendor/lib/modules/" + s for s in names).encode("ascii")
        self.assertEqual(wire["manifest"](data), list(names))
        for wrong in (b"", data[:-2], data + b"\n" + data, data.replace(b"soc_fan", b"nsoc_fan"),
                      data.replace(b"max31760", b"#max31760"), data + b"\0", bytes((1 << 20) + 1)):
            with self.assertRaises(ValueError):
                wire["manifest"](wrong)


@unittest.skipUnless(IMAGES and (IMAGES / "dtbo.img").is_file() and (IMAGES / "vendor_boot.img").is_file(),
                     "NX729J_ADSP_MODEM should be in the HyperOS4 images directory")
class Retail(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with (IMAGES / "dtbo.img").open("rb") as f:
            cls.o = list(wire["overlays"](f))[14]
        with (IMAGES / "vendor_boot.img").open("rb") as f:
            cls.b = list(wire["DT"]["base_trees"](f))[-1]
        cls.overlay = wire["check_overlay"](cls.o)
        cls.base = wire["Tree"](cls.b)

    def test_images(self):
        with (IMAGES / "vendor_boot.img").open("rb") as boot, (IMAGES / "dtbo.img").open("rb") as table:
            result = wire["check"](boot, table)
        self.assertEqual([result[k] for k in ("base_dtbs", "dtbo_count", "nx729j_index")], [7, 29, 14])
        self.assertEqual(result["epss"]["cpus"], [3, 4, 1])
        self.assertFalse(result["epss"]["frequency_sampled"])
        self.assertEqual(result["thermal"], {"banks": [16, 16, 9], "zones": 41,
                         "direct_cpu0": [1, 1], "ddr": [1, 9], "hardware_sampled": False})
        self.assertFalse(result["fan"]["raise_voltage"] or result["runtime_checked"] or result["overlays_applied"])
        self.assertEqual(result["fan"]["ocp_ppid"], "1d0")
        self.assertEqual(result["usb"]["maximum_speed"], "super-speed-plus")
        self.assertIsNone(result["usb"]["negotiated_mbps"])
        self.assertIsNone(result["usb"]["qmp_same_order"])
        self.assertEqual(result["bluetooth"]["shared_rails"], ["L15B", "S4E", "S4G", "S6G"])
        self.assertEqual(result["bluetooth"]["qup2_sid"], "0x423")
        self.assertFalse(result["bluetooth"]["dma_ownership_checked"])
        self.assertEqual(result["qup2_peer"]["gpi_dma_sid"], "0x436")
        self.assertEqual(result["audio"]["rx_id"], "240217010d00")
        self.assertEqual(result["audio"]["tx_id"], "230217010d00")
        self.assertIsNone(result["audio"]["amp_revision"])
        self.assertEqual(result["thermistors"]["channels"], {
            "xo-therm": "044", "skin-msm-therm": "144", "cam-flash-therm": "145", "wlan-therm": "146",
            "pa-therm-1": "147", "rear-tof-therm": "148", "usb-therm": "747", "wls-therm": "749"})
        self.assertFalse(result["thermistors"]["hardware_sampled"])
        self.assertEqual(result["die_adc"], {"channels": {
            "pmk8550":"003", "pm8550":"103", "pm8550b":"703", "pm8550b_lite":"718",
            "pm8550vs_c":"203", "pm8550vs_d":"303", "pm8550vs_e":"403",
            "pm8550vs_g":"603", "pm8550ve":"503"},
            "calibration":"absolute", "prescale":[1,1], "hardware_sampled":False})
        self.assertEqual(result["pmic_alarms"], {
            "pm8550":{"ppid":"10a","adc":"103"}, "pm8550b":{"ppid":"70a","adc":"703"},
            "pm8550b_lite":{"ppid":"70c","adc":"718"}})
        self.assertEqual(result["voltage_adc"], {
            "channels": {"pm8550_vph_pwr": "18e", "pm8550b_vph_pwr": "78e", "pm8550b_vbat_sns_qbg": "78f"},
            "calibration": "absolute", "prescale": [1, 3], "hardware_sampled": False,
            "pack_voltage_verified": False})
        self.assertEqual(result["bcl"], {"pm8550b_ppid":"747", "ibat_channels":[0,1],
                                         "pmic7_threshold":True, "qg_5a":False, "ccm":False,
                                         "nvmem_scale":False, "sampled":False})
        self.assertEqual(result["socinfo"], {"smem_base": "0x81d00000", "bytes": 0x200000,
                                             "hwlock": 3, "sampled": False})

    def test_socinfo_reservation(self):
        smem = self.base.get("/soc/qcom,smem")
        area = self.base.get("/reserved-memory/smem_region@81d00000")
        self.reject(area, "reg", props(0, 0x81d00000, 0, 0x201000), True)
        self.reject(area, "no-map", props(1), True)
        self.reject(smem, "memory-region", props(0), True)
        self.reject(smem, "hwlocks", props(*smem.cells("hwlocks")[:1], 2), True)
        self.reject(self.base.get("/soc/hwlock"), "syscon", props(0, 0, 0x1000), True)
        self.reject(self.base.get("/soc/syscon@1f40000"), "reg", props(0x1f41000, 0x20000), True)

    def test_alarm_channels(self):
        frag=wire["fragment"]
        a = self.overlay.get(frag(2)+"/qcom,pm8550b@7/pm8550b-temp-alarm-lite@c00")
        self.reject(a, "reg", props(0xa00))
        self.reject(a, "interrupts", props(7,0xa,0,3))
        self.reject(a, "io-channels", props(a.cells("io-channels")[0],0x703))
        adc = self.overlay.get(frag(8)+"/qcom,pmk8550@0/vadc@9000/pm8550_die_temp")
        self.reject(adc,"qcom,pre-scaling",props(1,3))
        normal=self.overlay.get(frag(3)+"/pm8550b_tz")
        self.reject(self.overlay.get(frag(3)+"/pm8550b_lite_tz"),"thermal-sensors",normal.properties["thermal-sensors"])

    def test_die_mux_and_defaults(self):
        base = wire["fragment"](8) + "/qcom,pmk8550@0/vadc@9000/"
        for name, channel in wire["DIE_CHANNELS"]:
            n = self.overlay.get(base+name+"_die_temp")
            self.reject(n, "reg", props(channel ^ 1))
            self.reject(n, "qcom,pre-scaling", props(1, 3))
            for key, value in (("qcom,decimation", props(85)), ("qcom,ratiometric", b""),
                               ("qcom,hw-settle-time", props(200)), ("qcom,adc-tm-type", props(1))):
                self.assertNotIn(key, n.properties)
                try:
                    n.properties[key] = value
                    with self.assertRaises(ValueError):
                        wire["check_overlay"](self.o)
                finally:
                    del n.properties[key]

    def test_voltage_mux_and_defaults(self):
        base = wire["fragment"](8) + "/qcom,pmk8550@0/vadc@9000/"
        for name, channel in wire["VOLTAGE_CHANNELS"]:
            n = self.overlay.get(base+name)
            self.reject(n, "reg", props(channel ^ 0x200))
            self.reject(n, "label", b"other\0")
            self.reject(n, "qcom,pre-scaling", props(1, 1))
            for key, value in (("qcom,decimation", props(85)), ("qcom,ratiometric", b""),
                               ("qcom,hw-settle-time", props(200)), ("qcom,adc-tm-type", props(1))):
                self.assertNotIn(key, n.properties)
                try:
                    n.properties[key] = value
                    with self.assertRaises(ValueError):
                        wire["check_overlay"](self.o)
                finally:
                    del n.properties[key]

    def test_thermistor_mux(self):
        frag = wire["fragment"]
        adc = frag(8) + "/qcom,pmk8550@0/vadc@9000"
        self.reject(self.overlay.get(adc), "reg", props(0x9000, 0x7100))
        self.reject(self.overlay.get(adc), "interrupts", props(0, 0x90, 1, 1, 0, 0x90, 1, 1))
        for name, zone, channel in wire["THERMISTORS"]:
            n = self.overlay.get(adc+"/"+name)
            self.reject(n, "reg", props(channel ^ 1))
            self.reject(n, "qcom,pre-scaling", props(1, 3))
            self.reject(n, "qcom,hw-settle-time", props(20))
            self.reject(n, "qcom,ratiometric", props(0))
            self.reject(self.overlay.get(frag(12)+"/"+zone), "thermal-sensors",
                        props(self.overlay.get(adc).scalar("phandle"), channel ^ 1))
        self.reject(self.base.symbol("spmi_bus"), "qcom,ee", props(1), True)
        self.reject(self.base.symbol("spmi_bus"), "reg", props(0xc42d000, 0x4000), True)

    @unittest.skipUnless(QMP.is_file(), "requires pinned QcomQmpUsb3.h")
    def test_linux_usb3_parameters(self):
        header = QMP.read_bytes()
        qmp = wire["qmp_header"](header)
        ss = self.base.symbol("usb_qmp_dp_phy")
        self.assertFalse(wire["check_qmp"](ss, qmp))
        self.assertEqual(len(qmp), 165)
        with self.assertRaises(ValueError):
            wire["qmp_header"](header.replace(b"0x1000", b"0x1004", 1))
        for altered in (qmp[:-1], qmp[1:] + [qmp[1]], qmp[:-1] + [(qmp[-1][0], qmp[-1][1] ^ 1)]):
            with self.assertRaises(ValueError):
                wire["check_qmp"](ss, altered)

    def reject(self, node, key, changed, base=False):
        orig = node.properties[key]
        try:
            node.properties[key] = changed
            with self.assertRaises(ValueError):
                if base:
                    wire["check_base"](self.b, self.overlay)
                else:
                    wire["check_overlay"](self.o)
        finally:
            node.properties[key] = orig

    def test_epss(self):
        ctrl = self.base.symbol("cpufreq_hw")
        for key in ("reg", "clocks", "#freq-domain-cells", "interrupts"):
            self.reject(ctrl, key, props(*ctrl.cells(key)[:-1], 99), base=True)
        for index in range(8):
            self.reject(self.base.symbol(f"CPU{index}"), "qcom,freq-domain",
                        props(*ctrl.cells("phandle"), 3), base=True)

    def test_bad_base_references(self):
        for symbol, key in (("usb0", "phandle"), ("eusb2_phy0", "vdd-supply"),
                            ("usb_qmp_dp_phy", "core-supply"), ("L3F", "regulator-min-microvolt"),
                            ("pm_humu_l16", "regulator-max-microvolt")):
            self.reject(self.base.symbol(symbol), key, props(0), True)
        radio = self.base.get("/soc/qcom,qupv3_i2c_geni_se@9c0000/i2c@988000/nq@64")
        self.reject(radio, "rtc6226,vdd-supply-voltage", props(2800000, 3312000), True)
        self.reject(radio, "vdd-supply", props(self.base.symbol("L1E").scalar("phandle")), True)
        dwc3 = self.base.get("/soc/ssusb@a600000/dwc3@a600000")
        self.reject(dwc3, "maximum-speed", b"high-speed\0", True)
        self.reject(dwc3.parent, "qcom,core-clk-rate", props(66666667), True)
        ss = self.base.symbol("usb_qmp_dp_phy")
        self.reject(ss, "qcom,qmp-phy-reg-offset", props(0), True)
        self.reject(ss, "qcom,qmp-phy-init-seq", props(0x1000, 0), True)
        self.reject(ss, "clock-names", b"ref_clk\0", True)
        overlay = self.overlay.get(wire["fragment"](20))
        overlay.properties["maximum-speed"] = b"high-speed\0"
        try:
            with self.assertRaisesRegex(ValueError, "overlay USB"):
                wire["check_overlay"](self.o)
        finally:
            del overlay.properties["maximum-speed"]
        self.reject(dwc3, "iommus", props(self.base.symbol("apps_smmu").scalar("phandle"), 65, 0), True)
        self.reject(dwc3, "qcom,iommu-dma-addr-pool", props(0, 0x60000000), True)
        self.reject(self.base.symbol("ucsi").parent, "qcom,subsys-name", b"modem\0", True)

    def test_bcl_current_sensors(self):
        for symbol in ("pm8550_bcl", "pm8550b_bcl"):
            node = self.overlay.symbol(symbol)
            self.reject(node, "reg", props(0x4800, 0x100))
            self.reject(node, "qcom,pmic7-threshold", props(1))
            for extra in ("qcom,ibat-use-qg-adc-5a", "qcom,ibat-ccm-hw-support", "nvmem-cell-names"):
                node.properties[extra] = b""
                try:
                    with self.assertRaisesRegex(ValueError, "BCL"):
                        wire["bcl_profile"](self.overlay)
                finally:
                    del node.properties[extra]
        for index, zone in enumerate(wire["BCL_ZONES"]):
            node = self.overlay.get(wire["fragment"](3) + "/" + zone)
            self.reject(node, "thermal-sensors", props(node.cells("thermal-sensors")[0], 1 - index))
            self.reject(node, "thermal-sensors", props(self.overlay.symbol("pm8550_bcl").scalar("phandle"), index))

    def test_watchdog_second_resource(self):
        pdc = self.base.get("/soc/interrupt-controller@b220000")
        self.reject(pdc, "reg", props(0xb220000, 0x30000), True)
        self.reject(pdc, "reg", props(0xb220000, 0x30000, 0x174000fc, 0x64), True)
        self.reject(pdc, "qcom,pdc-ranges", props(0, 479, 94), True)
        pdc.properties["qcom,scm-spi-cfg"] = b""
        try:
            with self.assertRaisesRegex(ValueError, "watchdog PDC"):
                wire["sensor_routes"](self.base, self.overlay)
        finally:
            del pdc.properties["qcom,scm-spi-cfg"]

    def test_qsh_registry_contexts_and_shared_led_interrupt(self):
        self.reject(self.o, "qcom,msm-id", props(600, 0x20000))
        led = self.overlay.get(wire["fragment"](70) + "/aw22xxx_led@6a")
        self.reject(led, "irq-gpio", props(0xffffffff, 14, 0x2002))
        radio = self.base.get("/soc/qcom,qupv3_i2c_geni_se@9c0000/i2c@988000/nq@64")
        self.reject(radio, "fmint-gpio", props(self.base.symbol("tlmm").scalar("phandle"), 14, 0), True)
        self.reject(radio, "vio-supply", radio.properties["vdd-supply"], True)
        for context in (10, 14):
            node = self.base.get(f"/soc/qcom,msm_fastrpc/qcom,msm_fastrpc_compute_cb{context}")
            self.reject(node, "label", b"cdsprpc-smd\0", True)
            self.reject(node, "qcom,iommu-faults", b"stall-disable\0", True)
            self.reject(node, "dma-coherent", props(1), True)
            for extra in ("qcom,secure-context-bank", "dma-noncoherent"):
                node.properties[extra] = b""
                try:
                    with self.assertRaises(ValueError):
                        wire["sensor_routes"](self.base, self.overlay)
                finally:
                    del node.properties[extra]
            self.reject(node, "qcom,iommu-dma-addr-pool", props(0, 0x98000000), True)
            ids = node.cells("iommus")
            ids[2] = 0
            self.reject(node, "iommus", props(*ids), True)

    def test_bluetooth_is_a_qup2_client_with_shared_rails(self):
        t, overlay = self.base, self.overlay
        uart = t.symbol("qupv3_se14_4uart")
        bt = t.get("/soc/bt-qca-converged/bt_kiwi")
        wlan = t.get("/soc/qcom,cnss-qca-converged/chip_cfg@1")
        tx = t.get("/soc/pinctrl@f000000/qupv3_se14_4uart_pins/qupv3_se14_tx/config")
        second = t.get("/__symbols__").strings("qupv3_2")[0] + "/i2c@880000"
        for node, key, data in (
            (t.nodes[second], "status", b"okay\0"),
            (t.symbol("gpi_dma2"), "iommus", uart.parent.properties["iommus"]),
            (t.nodes[second], "dmas", props(0)),
            (uart.parent, "iommus", props(t.symbol("apps_smmu").scalar("phandle"), 0x40, 0)),
            (uart.parent, "qcom,iommu-geometry", props(0, 0x10000000)),
            (uart, "reg", props(0x89c000, 0x4000)),
            (uart, "interrupts-extended", props(1, 0, 493, 4, t.symbol("tlmm").scalar("phandle"), 79, 4)),
            (uart, "qcom,wakeup-byte", props(0xfc)),
            (uart, "pinctrl-2", uart.properties["pinctrl-1"]),
            (tx, "drive-strength", props(16)), (tx, "pins", b"gpio77\0"),
            (wlan, "supported-ids", props(0x1103)),
            (wlan, "vdd-wlan-rfa1-supply", wlan.properties["vdd-wlan-rfa2-supply"]),
            (bt, "qcom,bt-sw-ctrl-gpio", bt.properties["qcom,bt-reset-gpio"]),
            (bt, "qcom,bt-vdd-aon-config", props(980000, 980000, 0, 1)),
            (bt, "qcom,bt-vdd-rfa1-supply", bt.properties["qcom,bt-vdd-rfa2-supply"]),
        ):
            with self.subTest(key=key):
                self.reject(node, key, data, True)
        loc = ("/fragment@48", "target", 0)
        old = overlay.refs[loc]
        try:
            overlay.refs[loc] = "qupv3_se14_4uart"
            with self.assertRaisesRegex(ValueError, "review overlay"):
                wire["check_bluetooth"](t, overlay)
        finally:
            overlay.refs[loc] = old
        sar = overlay.get(wire["fragment"](76) + "/aw9620x_sar@12")
        for key, value in (("reg", props(0x13)), ("irq-gpio", props(0xffffffff, 79, 0))):
            original = sar.properties[key]
            try:
                sar.properties[key] = value
                with self.assertRaisesRegex(ValueError, "SAR route"):
                    wire["check_bluetooth"](t, overlay)
            finally:
                sar.properties[key] = original

    def test_accessory_channels_and_shared_routes(self):
        frag = wire["fragment"]
        for i, addr in ((75, 0x13), (76, 0x12)):
            sensor = self.overlay.get(frag(i) + f"/aw9620x_sar@{addr:x}")
            for key, v in (("reg", props(addr^1)), ("channel_use_flag", props(2)), ("sar-num", props(2)),
                           ("irq-gpio", props(0xffffffff, 15, 0)), ("interrupts", props(15, 0)),
                           ("pinctrl-2", sensor.properties["pinctrl-0"])):
                self.reject(sensor, key, v)
        for i, side in ((62, "r"), (64, "l")):
            motor = self.overlay.get(frag(i) + f"/haptic_hv_{side}@5A")
            self.reject(self.overlay.get(frag(i)), "qcom,clk-freq-out", props(400000))
            self.reject(motor, "reg", props(0x35))
            self.reject(motor, "irq-gpio", props(0xffffffff, 0, 0))
            self.reject(motor, "reset-gpio", props(0xffffffff, 121, 0))
            self.reject(motor, "f0_pre", props(0))
        self.reject(self.base.symbol("L9B"), "regulator-min-microvolt", props(2800000), True)
        hub = self.base.get("/soc/qcom,qupv3_i2c_geni_se@9c0000")
        gcc = self.base.symbol("gcc").scalar("phandle")
        self.reject(hub, "clocks", props(gcc, 90, gcc, 89), True)
        self.reject(hub, "reg", props(0x8c0000, 0x2000), True)
        for name in ("qupv3_se8_i2c", "qupv3_hub_i2c3", "qupv3_hub_i2c4", "qupv3_hub_i2c5"):
            controller = self.base.nodes[self.base.get("/__symbols__").strings(name)[0]]
            self.reject(controller, "interrupts", props(0,1,4), True)
            self.reject(controller, "clocks", props(42,0), True)
            self.reject(controller, "pinctrl-0", controller.properties["pinctrl-1"], True)
            pad = self.base.get(f"/soc/pinctrl@f000000/{name}_pins/{name}_scl_active/mux")
            self.reject(pad, "pins", b"gpio15\0", True)
            self.reject(pad, "function", b"gpio\0", True)

    def test_both_audio_endpoints_and_shared_i2c4(self):
        get, frag = self.overlay.get, wire["fragment"]
        codec = get(frag(51) + "/wcd938x-codec")
        self.reject(codec, "qcom,rx-slave", codec.properties["qcom,tx-slave"])
        self.reject(codec, "qcom,cdc-micbias2-mv", props(2500))
        self.reject(codec, "qcom,cdc-vdd-rxtx-voltage", props(2800000, 2800000))
        self.reject(codec, "qcom,tx_swr_ch_map", codec.properties["qcom,tx_swr_ch_map"][4:])
        for role, path in (("rx", "/rx-macro@6AC0000/rx_swr_master"),
                           ("tx", "/va-macro@6D44000/va_swr_master")):
            m = get(frag(51) + path)
            d = get(frag(51) + path + f"/wcd938x-{role}-slave")
            self.reject(d, "reg", props(0xd, 0x01170223 if role == "rx" else 0x01170224))
            self.reject(d, "reg", props(0x1000d, d.cells("reg")[1]))
            self.reject(m, "interrupts", props(0, 156, 4))
            self.reject(m, "swrm-io-base", props(0x6b10000, 0))
            key = "qcom,swr-port-mapping"
            mapping = m.cells(key)
            mapping[3] = 5
            self.reject(m, key, props(*mapping))
            self.reject(m, key, m.properties[key] * 2)
        self.reject(self.base.get("/soc/pinctrl@f000000/wcd938x_reset_sleep/config"),
                    "pins", b"gpio90\0", True)
        self.reject(get(frag(62) + "/haptic_hv_r@5A"), "reg", props(0x34))
        for addr in (0x34, 0x35):
            amp = get(frag(72) + f"/tfa98xx@{addr:x}")
            self.reject(amp, "reset-polarity", props(0))
            self.reject(amp, "reset-gpio", amp.properties["irq-gpio"])

    def test_swapped_external_and_local_fixups(self):
        fix = self.overlay.get("/__fixups__")
        self.reject(fix, "L3F", fix.properties["L3F"].replace(b"periph-5c3-", b"periph-4c3-"))
        self.reject(fix, "L9B", fix.properties["L9B"].replace(b"periph-1c9-", b"periph-1ce-"))
        self.reject(fix, "L16B", fix.properties["L16B"].replace(b"periph-1d0-", b"periph-1de-"))
        self.reject(self.base.get("/__symbols__"), "L16B", self.base.get("/__symbols__").properties["L15B"], True)
        self.reject(self.base.symbol("L16B").parent, "qcom,regulator-type", b"pmic4-ldo\0", True)
        for key in ("pm_humu_l16", "pm_humu_l5", "tlmm", "fsa4480", "usb_qmp_dp_phy", "ucsi", "usb0", "altmode"):
            self.reject(fix, key, b"")
        self.reject(fix, "pm_humu_l16", fix.properties["tlmm"])
        frag = wire["fragment"]
        fan = frag(69) + "/qcom,pm8550@1/qcom,fan@ef00"
        self.reject(self.overlay.get("/__local_fixups__" + fan), "pinctrl-0", props(4, 0))
        self.reject(self.overlay.get(fan), "pinctrl-0", props(*reversed(self.overlay.get(fan).cells("pinctrl-0"))))
        self.reject(self.overlay.get(fan + "/fan"), "pwms", props(1, 0, 1000000))
        self.reject(self.overlay.get(frag(19)), "usb-repeater", props(0))
        for i, suffix in ((20, "/port/endpoint"), (21, "/connector/port/endpoint")):
            ep = self.overlay.get(frag(i) + suffix)
            self.reject(ep, "remote-endpoint", props(ep.scalar("phandle")))

    def test_all_thermal_banks_and_positions(self):
        for i, group in enumerate(wire["TSENS"]):
            c = self.base.get(f"/soc/tsens{i}@{0xc271000+i*0x1000:x}")
            self.reject(c, "#qcom,sensors", props(len(group)-1), True)
            self.reject(c, "reg", props(*reversed(c.cells("reg"))), True)
            for j, name in enumerate(group):
                d = self.base.get("/soc/thermal-zones/" + name)
                self.reject(d, "thermal-sensors", props(c.scalar("phandle"), (j+1)%len(group)), True)

    def test_board_parameters(self):
        get, frag = self.overlay.get, wire["fragment"]
        for i in (24, 36):
            dp = get(frag(i) + "/qcom,dp_display@ae90000")
            for j in range(10):
                self.reject(dp, f"qcom,aux-cfg{j}-settings", b"\xff\xff")
            self.reject(dp, "qcom,max-pclk-frequency-khz", props(810000))
            self.reject(dp, "qcom,altmode-dev", props(0xffffffff, 1))
        self.reject(get(frag(61) + "/nubia_usb_switch_dp_gpio_ctrl"), "qcom,switch-en-gpio", props(0xffffffff, 91, 0))
        self.reject(get(frag(2) + "/qcom,pm8550b@7/qcom,eusb2-repeater@fd00"), "qcom,param-override-seq",
                    props(8, 0x51, 3, 0x54, 5, 0x57))
        self.reject(get(frag(68)), "regulator-max-microvolt", props(2800000))
