"""Audit the NX portion of the build manifest without running a kernel build."""
import ast
from pathlib import Path
import re
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
KIT = ROOT / "package"
SCRIPT = ROOT / "scripts/build-gop-legacy-display-27.py"


class Manifest(unittest.TestCase):
    def test_nx_sources(self):
        tree = ast.parse(SCRIPT.read_text(encoding="utf-8"))
        sources, host = set(), set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Assign) and any(
                    getattr(t, "id", "") == "nx_host_headers" for t in node.targets):
                names = host
            elif isinstance(node, ast.AugAssign) and getattr(node.target, "id", "") == "sources":
                names = sources
            elif isinstance(node, ast.Assign) and any(
                    getattr(t, "id", "") == "sources" for t in node.targets):
                names = sources
            else:
                continue
            names.update(v.value for v in ast.walk(node.value) if isinstance(v, ast.Constant)
                         and isinstance(v.value, str) and re.fullmatch(r"Nx\w+\.(?:c|cpp|h|inc)", v.value))
        self.assertTrue({"NxQupStart.cpp", "NxQupClock.h", "NxQupCheck.h", "NxQupDevices.h", "NxAccessoryBus.h", "NxTriggerRail.h", "NxTriggerSupply.h",
                         "NxAdspRequests.h", "NxHardwareControls.h", "NxEpss.h", "NxWcd.h", "NxBtCommand.c",
                         "NxAdc.h", "NxAcSync.h", "NxBcl.h", "NxAdcBridge.inc", "NxSocInfo.h", "NxPowerSensors.h", "NxDomainCheck.h"} <= sources)
        self.assertTrue({"NxNativeReport.h", "NxNativePipe.h", "NxNativeHost.h", "NxHidNative.inc", "NxNativeOutlets.inc",
                         "NxNativeController.cpp", "NxNativeBinding.h"} <= sources)
        self.assertTrue({"NxHub.h", "NxXhci.h", "NxXhciReplug.h", "NxMediaCheck.h", "NxBulkOnly.h", "NxSuperRead.h", "NxHubConfig.h", "NxHostStart.cpp",
                         "NxHostDma.h", "NxHostPhy.h", "NxHostRails.h", "NxHostReplug.inc", "NxPipe.h",
                         "NxDisplayUsb.h", "NxHidWatch.h", "NxDpUsbEvidence.h", "NxDesktop.h",
                         "NxAcmLive.h", "NxAcmPeripheral.h", "NxNcmEthernet.cpp", "NxNcmKernel.h",
                         "NxNcmWorker.h", "NxNcm.h", "NxNcmBlock.h",
                         "NxDpPresenter.h", "NxDesktopClient.inc"} <= sources)
        self.assertIn("'NxUsbNode', 'NxHostStart'", SCRIPT.read_text(encoding="utf-8"))
        self.assertIn("input_objects.append(usb_obj)", SCRIPT.read_text(encoding="utf-8"))
        self.assertEqual(len(re.findall(r"(?m)^\s*obj\s*=", SCRIPT.read_text(encoding="utf-8"))), 1)
        stage=(ROOT/"scripts/nx729j-kernel.py").read_text(encoding="utf-8")
        for symbol in ("nxhost_start", "nxucsi_events", "_nx_host_submit", "_nx_host_input", "_nx_host_text",
                       "nxdomains_query", "nxdomains", "_nx_domain_submit", "_nx_domains_text",
                       "nxsensors_query", "nxsensors", "_nx_sensors_submit", "_nx_sensors_text",
                       "nxsample_query", "nxsample", "_nx_trial_submit", "_nx_trial_text",
                       "nxhid_keep", "nxhid_watch", "_nx_hid_watch_submit", "_nx_hid_watch_text",
                       "_nx_hid_watch_begin", "_nx_hid_watch_live", "_nx_hid_watch_end", "_nx_hid_watch_report",
                       "_nx_usb_thermals",
                       "nxhost_rearm", "_nx_host_rearm",
                       "nxnative_outlets", "_nx_native_outlet_submit", "nxnative", "nxnative_start", "_nx_native_submit", "_nx_native_text",
                       "_nx_native_open", "_nx_native_end", "_nx_native_watch_ready",
                       "_nx_native_drained", "_nx_native_reopen",
                       "__ZTV18NxNativeController", "__ZTV12NxNativePort", "nx729j-physical-usb2",
                       "nxreplug", "nxreplug_check", "nxreplug_start", "_nx_replug_submit",
                       "_nx_replug_check_submit", "_nx_replug_text", "_nx_hid_replug_arm",
                       "nxepss_sample", "nxepss", "_nx_epss_status",
                       "nxqup_start", "nxqup", "_nx_qup_submit", "_nx_qup_snapshot",
                       "_nx_bt_qup_ready", "_nx_adsp_qup_live", "_armcpu_nx_qup_poll",
                       "_nx_trigger_rail", "_nx_battery_copy",
                       "nxgamekeys", "_nx_game_keys", "_nx_game_enable", "_nx_game_tick",
                       "nxaux_check", "nxaux_probe", "nxaux", "_nx_aux_input",
                       "_nx_aux_check_submit", "_nx_aux_submit", "_nx_aux_text",
                       "nxdp_train", "nxdp_link", "_nx_rbr_submit", "_nx_rbr_text",
                       "nxdp_pattern", "nxdp_video", "_nx_chart_submit", "_nx_chart_text",
                       "nxdp_scan_check", "nxdp_scan", "nxdp_plane",
                       "_nx_scan_check_submit", "_nx_scan_submit", "_nx_scan_text",
                       "nxdp_desk_check", "nxdp_desktop", "nxdp_session",
                       "_nx_desk_check_submit", "_nx_desk_submit", "_nx_desk_text",
                       "nxdp_stop", "_nx_desk_stop_submit",
                       "nxdp_hid_check", "nxdp_hid_start", "_nx_desktop_hid_begin",
                       "_nx_dock_check_submit", "_nx_dock_submit", "nxdp_native", "_nx_dock_native_submit",
                       "nxdp_pipe_check", "nxdp_pipe_park", "nxdp_pipe",
                       "_nx_park_check_submit", "_nx_park_submit", "_nx_park_text",
                       "nxacm_check", "nxacm_start", "nxacm_stop", "nxacm",
                       "_nx_pc_check_submit", "_nx_pc_submit", "_nx_pc_stop", "_nx_pc_text",
                       "_nx_pc_input", "_nx_pc_begin", "_nx_pc_run",
                       "nxncm_start", "nxncm", "_nx_ncm_submit", "_nx_ncm_text", "_nx_pc_network_ready",
                       "_nx_ncm_available", "_nx_ncm_attach", "__ZTV13NxNcmEthernet", "NX729JUSBNetwork", "NX729JNCM",
                       "_nx_desktop_begin", "_nx_desktop_attention", "_nx_desktop_proof", "_nx_desktop_portal",
                       "_nx_external_prepare", "_nx_external_signal",
                       "nxpan_refresh", "nxpan_refresh_info", "_nx_pan_refresh_submit", "_nx_pan_refresh_text",
                       "nxss_hid", "_nx_ss_hid_submit", "_nx_ss_hid_input", "nxss_check", "nxss_start", "_nx_ss_check_submit", "_nx_ss_submit", "_nx_ss_input",
                       "nxss_read", "_nx_ss_read_submit", "nxss_cold_read", "_nx_ss_cold_read_submit",
                       "nxss_cold_check", "nxss_cold", "nxss_cold_hid",
                       "_nx_ss_cold_check_submit", "_nx_ss_cold_submit", "_nx_ss_cold_hid_submit",
                       "nxdpair_check", "nxdpair_start", "_nx_dpair_input", "_nx_dpair_submit", "_nx_dpair_check_submit",
                       "nxscreen_hid_check", "nxscreen_hid_start", "_nx_screen_hid_input",
                       "_nx_screen_check_submit", "_nx_screen_hid_submit",
                       "nxscreen_audit_start", "_nx_screen_audit_input", "_nx_screen_audit_submit",
                       "nxhost_audit_start", "nxhost_audit", "nxhost_rails", "_nx_host_rails_text",
                       "nxprevdesk", "nxusb_start", "_nx_desk_prev_text",
                       "_nx_host_audit_submit", "_nx_host_audit_input", "_nx_host_audit_text",
                       "nxpan_cause", "_nx_pan_cause_text", "nxpd_contract", "_nx_pd_contract_text",
                       "nxwcn_ready", "_nx_wifi_adsp_ready"):
            self.assertIn("b'" + symbol + "\\0'", stage)
        self.assertTrue({"NxWcnPower.h", "NxBtFifo.h",
                         "NxAdcConvert.h", "NxFanFeedback.h",
                         "NxSensorFiles.h", "NxSensorRpc.h"} <= host)
        self.assertTrue(any(isinstance(n, ast.keyword) and n.arg == "nx729j_host_headers_sha256"
                            and isinstance(n.value, ast.DictComp)
                            and any(getattr(g.iter, "id", "") == "nx_host_headers" for g in n.value.generators)
                            for n in ast.walk(tree)))
        self.assertFalse(sources & host)
        for name in host | sources:
            self.assertTrue((KIT / name).is_file(), name)
        if (ROOT / ".git").exists() and shutil.which("git"):
            tracked = subprocess.check_output(
                ["git", "ls-files", "--", "package/Nx*"], cwd=ROOT, text=True)
            expected = {Path(line).name for line in tracked.splitlines()
                        if Path(line).suffix in (".h", ".inc", ".c", ".cpp")}
            self.assertFalse(expected - (sources | host), expected - (sources | host))
        # A new include from production code must not remain classified as host-only.
        for path in KIT.iterdir():
            if path.name in host or path.suffix not in (".cpp", ".c", ".inc", ".h"):
                continue
            if path.name.startswith("Nx") and path.name not in sources:
                continue
            includes = set(re.findall(r'^\s*#\s*include\s*["<](Nx\w+\.h)[">]',
                                      path.read_text(encoding="utf-8", errors="replace"), re.M))
            self.assertFalse(includes & host, (path.name, includes & host))
