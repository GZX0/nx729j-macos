#!/usr/bin/env python3
"""Build-side helpers for a kernel-only update. Run from the pinned UniXNU tree."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import uuid


def bind(config, identity):
    if not identity or str(uuid.UUID(identity)).upper() != identity or not uuid.UUID(identity).int:
        raise ValueError("NX729J_DATA_UUID must be the uppercase APFS Data volume UUID")
    text, count = re.subn(r'^CONFIG_XNU_OWNER_DATA_VOLUME_UUID=.*$',
                          f'CONFIG_XNU_OWNER_DATA_VOLUME_UUID="{identity}"',
                          config.read_text(), flags=re.M)
    if count != 1:
        raise ValueError("expected one Data UUID setting")
    config.write_text(text)


def stage(ctx, kernel, payload):
    spec = ctx.board['payload']
    if not spec.get('panic_screen') or spec.get('entry_probe_reset_delay'):
        raise ValueError("expected panic screen without timed reset")
    src = ctx.work / 'kernel/kernel.macho'
    data = src.read_bytes()
    identity = ctx.need_config()['XNU_OWNER_DATA_VOLUME_UUID'].encode()
    if data.count(identity) != 1 or any(marker not in data for marker in (
            b'_source_corecrypto14_bootstrap\0', b'NX729J UFS route changed before handoff',
            b'NXWDT t=', b'NXMON t=', b'NXRUN ms=', b'NXLOG ms=', b'NXFRAME valid=', b'NXDISP kext=',
            b'NXWAIT step=', b'after_x2=', b'NXPANEL AppleDisplay', b'AppleDisplay\0',
            b'NXGPU stopped at ZAP stage=', b'NXGPU stopped before Metal',
            b'nxhost_start\0', b'nxhost\0', b'nxucsi_events\0', b'nxpan_rx\0',
            b'nxdomains_query\0', b'nxdomains\0', b'_nx_domain_submit\0', b'_nx_domains_text\0',
            b'nxsensors_query\0', b'nxsensors\0', b'_nx_sensors_submit\0', b'_nx_sensors_text\0',
            b'nxsample_query\0', b'nxsample\0', b'_nx_trial_submit\0', b'_nx_trial_text\0',
            b'nxhid_start\0', b'_nx_hid_submit\0', b'_nx_hid_input\0',
            b'nxscroll\0', b'nxscroll_diag\0', b'_nx_scroll_mode\0', b'_nx_scroll_counters\0',
            b'nxhid_diag\0', b'_nx_hid_diag_text\0',
            b'nxhid_outlets\0', b'_nx_hid_outlet_submit\0',
            b'nxnative_outlets\0', b'_nx_native_outlet_submit\0',
            b'nxnative\0', b'nxnative_start\0', b'_nx_native_submit\0', b'_nx_native_text\0',
            b'_nx_native_open\0', b'_nx_native_end\0', b'_nx_native_watch_ready\0',
            b'_nx_native_drained\0', b'_nx_native_reopen\0',
            b'__ZTV18NxNativeController\0', b'__ZTV12NxNativePort\0', b'nx729j-physical-usb2\0',
            b'nxhid_keep\0', b'nxhid_watch\0', b'_nx_hid_watch_text\0', b'_nx_hid_watch_submit\0',
            b'_nx_hid_watch_begin\0', b'_nx_hid_watch_live\0', b'_nx_hid_watch_end\0', b'_nx_hid_watch_report\0',
            b'_nx_usb_thermals\0',
            b'nxhost_rearm\0', b'_nx_host_rearm\0',
            b'nxreplug_check\0', b'nxreplug_start\0', b'nxreplug\0',
            b'_nx_replug_check_submit\0', b'_nx_replug_submit\0', b'_nx_replug_text\0', b'_nx_hid_replug_arm\0',
            b'nxepss_sample\0', b'nxepss\0', b'_nx_epss_status\0',
            b'nxqup_start\0', b'nxqup\0', b'_nx_qup_submit\0', b'_nx_qup_snapshot\0',
            b'_nx_bt_qup_ready\0', b'_nx_adsp_qup_live\0', b'_armcpu_nx_qup_poll\0',
            b'_nx_trigger_rail\0', b'_nx_battery_copy\0',
            b'nxgamekeys\0', b'_nx_game_keys\0', b'_nx_game_enable\0', b'_nx_game_tick\0',
            b'_nx_usb_hid_ready\0', b'_nx_usb_hid_report\0', b'_nx_usb_hid_revoke\0',
            b'nxhost_audit_start\0', b'nxhost_audit\0', b'_nx_host_audit_submit\0',
            b'_nx_host_audit_input\0', b'_nx_host_audit_text\0',
            b'nxhost_rails\0', b'_nx_host_rails_text\0',
            b'nxprevdesk\0', b'nxusb_start\0', b'_nx_desk_prev_text\0',
            b'nxss_hid\0', b'_nx_ss_hid_submit\0', b'_nx_ss_hid_input\0', b'nxss_check\0', b'nxss_start\0', b'_nx_ss_check_submit\0', b'_nx_ss_submit\0', b'_nx_ss_input\0',
            b'nxss_read\0', b'_nx_ss_read_submit\0', b'nxss_cold_read\0', b'_nx_ss_cold_read_submit\0',
            b'nxss_cold_check\0', b'nxss_cold\0', b'nxss_cold_hid\0',
            b'_nx_ss_cold_check_submit\0', b'_nx_ss_cold_submit\0', b'_nx_ss_cold_hid_submit\0',
            b'nxaux_check\0', b'nxaux_probe\0', b'nxaux\0', b'_nx_aux_input\0',
            b'_nx_aux_check_submit\0', b'_nx_aux_submit\0', b'_nx_aux_text\0',
            b'nxdp_train\0', b'nxdp_link\0', b'_nx_rbr_submit\0', b'_nx_rbr_text\0',
            b'nxdp_pattern\0', b'nxdp_video\0', b'_nx_chart_submit\0', b'_nx_chart_text\0',
            b'nxdp_scan_check\0', b'nxdp_scan\0', b'nxdp_plane\0',
            b'_nx_scan_check_submit\0', b'_nx_scan_submit\0', b'_nx_scan_text\0',
            b'nxdp_desk_check\0', b'nxdp_desktop\0', b'nxdp_session\0',
            b'_nx_desk_check_submit\0', b'_nx_desk_submit\0', b'_nx_desk_text\0',
            b'nxdp_stop\0', b'_nx_desk_stop_submit\0',
            b'nxdp_hid_check\0', b'nxdp_hid_start\0', b'_nx_desktop_hid_begin\0',
            b'_nx_dock_check_submit\0', b'_nx_dock_submit\0', b'nxdp_native\0', b'_nx_dock_native_submit\0',
            b'nxdp_pipe_check\0', b'nxdp_pipe_park\0', b'nxdp_pipe\0',
            b'_nx_park_check_submit\0', b'_nx_park_submit\0', b'_nx_park_text\0',
            b'nxacm_check\0', b'nxacm_start\0', b'nxacm_stop\0', b'nxacm\0',
            b'_nx_pc_check_submit\0', b'_nx_pc_submit\0', b'_nx_pc_stop\0', b'_nx_pc_text\0',
            b'_nx_pc_input\0', b'_nx_pc_begin\0', b'_nx_pc_run\0',
            b'nxncm_start\0', b'nxncm\0', b'_nx_ncm_submit\0', b'_nx_ncm_text\0',
            b'_nx_pc_network_ready\0', b'_nx_ncm_available\0', b'_nx_ncm_attach\0',
            b'__ZTV13NxNcmEthernet\0', b'NX729JUSBNetwork\0', b'NX729JNCM\0',
            b'_nx_desktop_begin\0', b'_nx_desktop_attention\0', b'_nx_desktop_proof\0', b'_nx_desktop_portal\0',
            b'_nx_external_prepare\0', b'_nx_external_signal\0',
            b'nxpan_refresh\0', b'nxpan_refresh_info\0', b'_nx_pan_refresh_submit\0', b'_nx_pan_refresh_text\0',
            b'nxdpair_check\0', b'nxdpair_start\0', b'_nx_dpair_input\0',
            b'_nx_dpair_submit\0', b'_nx_dpair_check_submit\0',
            b'nxscreen_hid_check\0', b'nxscreen_hid_start\0', b'_nx_screen_hid_input\0',
            b'_nx_screen_check_submit\0', b'_nx_screen_hid_submit\0',
            b'nxscreen_audit_start\0', b'_nx_screen_audit_input\0', b'_nx_screen_audit_submit\0',
            b'nxpan_cause\0', b'_nx_pan_cause_text\0',
            b'nxpd_contract\0', b'_nx_pd_contract_text\0',
            b'nxwcn_ready\0', b'_nx_wifi_adsp_ready\0',
            b'host=%s gen=%u step=%s', b'NX729J USB2 powered-hub enumeration',
            b'_nx_host_submit\0', b'_nx_host_input\0', b'_nx_host_text\0')):
        raise ValueError("kernel does not match this installation or diagnostic build")
    dest = Path('nx729j.macho').resolve()
    shutil.copyfile(src, dest)
    # Match scripts/unixnu/payload.py at the pinned revision, without building a Data disk.
    line = payload.check_args(spec['kernel_args'])
    args = ' '.join([line, *spec.get('install', {}).get('confirm_args', [])])
    subprocess.run([sys.executable, 'scripts/patch-xnu-entry-probe.py', dest,
                    '--panic-screen', '--no-reset'], cwd=ctx.tree, check=True,
                   env=dict(os.environ, UNIXNU_UEFI=str(Path('../uefi-sheng').resolve())))
    subprocess.run([sys.executable, 'scripts/seal-source-crypto-kernel.py', dest,
                    '--kernel-args', args], cwd=ctx.tree, check=True,
                   env=dict(os.environ, **kernel.version_env({}, ctx)))
    print("Staged kernel SHA256", hashlib.sha256(dest.read_bytes()).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['bind', 'stage'])
    action = parser.parse_args().action
    sys.path.insert(0, str(Path('scripts').resolve()))
    from unixnu import cli, kernel, payload
    from unixnu.config import Context
    ctx = Context(cli.parser().parse_args(['build', 'kernel', '-D', '../device', '--os', 'macos-27']))
    if action == 'bind':
        bind(ctx.config_path, os.environ.get('NX729J_DATA_UUID'))
    else:
        stage(ctx, kernel, payload)


if __name__ == '__main__':
    main()
