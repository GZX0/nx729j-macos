#!/usr/bin/env python3
"""Compile the WiFi module (Ath12kWifi) to kernel objects for the board build. Usage: build-ath12k-wifi.py <module dir> <output dir>
Prints one line "OBJ <path>" per object. The module fetches its pinned public sources with tools/fetch-sources.sh and lays out its generated include trees with tools/prepare.sh first."""
import hashlib, json, shlex, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from kernel_target import TRIPLE


def nx729j_rx_align(source):
    """Align empty RX buffers before the WCN7850 receives the DMA address."""
    signature = "int ath12k_dp_rx_bufs_replenish(struct ath12k_dp *dp,"
    if source.count(signature) != 1:
        raise ValueError("unexpected ath12k RX refill function")
    start = source.index(signature)
    end = source.index("\n}", start)
    # The shim reserves 32 bytes on a 64-byte-aligned allocation. Pulling
    # from an empty skb fails. Reserve the padding instead so both data and
    # tail advance, and the mapping covers only the remaining capacity.
    block = """\
		skb = dev_alloc_skb(DP_RX_BUFFER_SIZE +
				    DP_RX_BUFFER_ALIGN_SIZE);
		if (!skb)
			break;

		if (!IS_ALIGNED((unsigned long)skb->data,
				DP_RX_BUFFER_ALIGN_SIZE)) {
			skb_pull(skb,
				 PTR_ALIGN(skb->data, DP_RX_BUFFER_ALIGN_SIZE) -
				 skb->data);
		}

		paddr = dma_map_single(dp->dev, skb->data,
				       skb->len + skb_tailroom(skb),
				       DMA_FROM_DEVICE);"""
    if source.count(block) != 1 or block not in source[start:end]:
        raise ValueError("unexpected ath12k RX buffer allocation or mapping")
    return source.replace(block, block.replace("skb_pull(", "skb_reserve("), 1)


def nx729j_qmi(source):
    """Bind WLFW's decoded reply to the firmware callback before loading BDF.

    Only generate a private copy of the pinned driver's qmi.c. Do not change
    its source tree, other platforms, or the QMI message layout.
    """
    signature = "int ath12k_qmi_request_target_cap(struct ath12k_base *ab)\n{"
    if source.count(signature) != 1:
        raise ValueError("unexpected target capability function")
    start = source.index(signature)
    end = source.index("\n}", start)
    body = source[start:end]
    before = "\tret = qmi_txn_init("
    after = "\tif (resp.chip_info_valid) {"
    if (body.count(before) != 1 or body.count(after) != 1 or
            not body.index(before) < body.index("qmi_txn_wait(") <
            body.index("resp.resp.result != QMI_RESULT_SUCCESS_V01") < body.index(after)):
        raise ValueError("unexpected target capability sequence")
    body = body.replace(before, "\tnx_wlan_target_begin();\n" + before)
    body = body.replace(after, """\
	if (nx_wlan_target_accept(resp.chip_info.chip_id, resp.chip_info.chip_family,
	                          resp.board_info.board_id, resp.soc_info.soc_id,
	                          !!resp.chip_info_valid | (!!resp.board_info_valid << 1) |
	                          (!!resp.soc_info_valid << 2), resp.resp.error)) {
		ret = -EINVAL;
		goto out;
	}
""" + after)
    source = source[:start] + body + source[end:]
    # The board returns complete ELF and regulatory files via API 1. A
    # rejected BDF must never be substituted with a generic tablet payload.
    for fn, file in (("fetch_bdf", "board.bin"), ("fetch_regdb", "regdb.bin")):
        old = f"ret = ath12k_core_{fn}(ab, &bd);"
        if source.count(old) != 1:
            raise ValueError("missing NX729J firmware lookup")
        source = source.replace(old, f'ret = ath12k_core_fetch_board_data_api_1(ab, &bd, "{file}");')
    retry = '\t\tif (type == ATH12K_QMI_BDF_TYPE_ELF) {\n\t\t\tath12k_core_free_bdf(ab, &bd);'
    if source.count(retry) != 1 or source.count("qmi fallback board.bin load") != 1:
        raise ValueError("unexpected BDF fallback")
    left = source.index(retry)
    right = source.index('\t} else if (type == ATH12K_QMI_BDF_TYPE_ELF)', left)
    if 'qmi fallback board.bin load' not in source[left:right] or right - left > 900:
        raise ValueError("unexpected BDF fallback extent")
    source = source[:left] + source[right:]
    return ("extern void nx_wlan_target_begin(void);\n"
            "extern int nx_wlan_target_accept(unsigned, unsigned, unsigned, unsigned, unsigned, unsigned);\n" + source)


def nx729j_qmi_interface(source):
    """Check the matching target transaction before using optional fields."""
    old = "ret = qmi_decode_message(buf, len, txn->ei, txn->dest);"
    if source.count(old) != 1:
        raise ValueError("unexpected Linux QMI response dispatch")
    return ("struct qmi_txn;\nextern int nx_qmi_reply(struct qmi_txn *, const void *, unsigned long);\n"
            + source.replace(old, "ret = nx_qmi_reply(txn, buf, len);"))


def nx729j_qmi_runtime(source):
    """Preserve the Linux decoder and firmware lifecycle, including non-CAP transactions."""
    # The transport looks up the outstanding transaction first. Check the
    # actual header and TLV bounds before interpreting an omitted board as 255.
    source += """
extern int nx_wifi_cap_fields(const void *, unsigned long, unsigned, unsigned *);
int nx_qmi_reply(struct qmi_txn *txn, const void *buf, unsigned long len)
{
	struct qmi_wlanfw_cap_resp_msg_v01 *r = txn->dest;
	unsigned fields[4];
	int mask, ret;

	if (txn->ei != qmi_wlanfw_cap_resp_msg_v01_ei)
		return qmi_decode_message(buf, len, txn->ei, txn->dest);
	mask = nx_wifi_cap_fields(buf, len, txn->id, fields);
	if (mask < 0)
		return -EINVAL;
	ret = qmi_decode_message(buf, len, txn->ei, txn->dest);
	if (ret < 0)
		return ret;
	if (mask != (!!r->chip_info_valid | (!!r->board_info_valid << 1) |
	             (!!r->soc_info_valid << 2)) ||
	    ((mask & 1) && (fields[0] != r->chip_info.chip_id ||
	                   fields[1] != r->chip_info.chip_family)) ||
	    ((mask & 2) && fields[2] != r->board_info.board_id) ||
	    ((mask & 4) && fields[3] != r->soc_info.soc_id))
		return -EINVAL;
	return ret;
}
"""
    # The synchronous PCI probe returns before these async operations run.
    # Publish the current operation and its Linux errno in the same word.
    for stage, call in ((1, "ath12k_qmi_request_target_cap(ab)"),
                        (2, "ath12k_qmi_load_bdf_qmi(ab, ATH12K_QMI_BDF_TYPE_REGDB)"),
                        (3, "ath12k_qmi_load_bdf_qmi(ab, ATH12K_QMI_BDF_TYPE_ELF)"),
                        (4, "ath12k_qmi_wlanfw_m3_info_send(ab)"),
                        (6, "ath12k_core_qmi_firmware_ready(ab)")):
        line = "ret = " + call + ";"
        if source.count(line) != 1:
            raise ValueError("unexpected QMI stage: " + call)
        indent = "\t\t\t" if stage == 6 else "\t"
        source = source.replace(line, (f"nx_wlan_step({stage}, 0);\n{indent}{line}\n"
                                      f"{indent}nx_wlan_step(ret < 0 ? {stage} : {stage+1}, ret < 0 ? ret : 0);"))
    return "extern void nx_wlan_step(unsigned, int);\n" + source


module = Path(sys.argv[1]).resolve()
out = Path(sys.argv[2]).resolve()
out.mkdir(parents=True, exist_ok=True)
(out / 'build-report.json').unlink(missing_ok=True)
raw = out / 'raw'
raw.mkdir(exist_ok=True)
subprocess.run(['bash', str(module / 'tools/fetch-sources.sh')], check=True, stdout=subprocess.DEVNULL)
subprocess.run(['bash', str(module / 'tools/prepare.sh')], check=True, stdout=subprocess.DEVNULL)
clang = subprocess.run(['xcrun', '-f', 'clang'], check=True, capture_output=True, text=True).stdout.strip()
resource = subprocess.run([clang, '-print-resource-dir'], check=True, capture_output=True, text=True).stdout.strip() + '/include'
flags = ['-target', TRIPLE, '-mkernel', '-Os', '-g0', '-ffreestanding', '-fno-builtin', '-fno-common', '-fno-strict-aliasing', '-fwrapv',
         '-fno-stack-protector', '-Wno-incompatible-pointer-types', '-Wno-error', '-fno-delete-null-pointer-checks', '-mgeneral-regs-only', '-momit-leaf-frame-pointer', '-std=gnu11', '-w',
         f'-fmacro-prefix-map={module}=Ath12kWifi',
         '-DCONFIG_ATH12K_DEBUG', '-DCONFIG_CFG80211=1', '-DCONFIG_MAC80211=1',
         '-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0', '-DCONFIG_MAC80211_RC_DEFAULT=""',
         '-nostdinc', '-isystem', str(module / 'shim/libc'), '-isystem', resource, '-include', 'lx_pci.h',
         '-I', str(module / 'shim/include'), '-I', str(module / 'include'), '-I', str(module / 'out/pinned'), '-I', str(module / 'src')]
flags += ['-I', str(module / 'out')]
trees = {'ath12k': ['-I', str(module / 'out/ath12k-src'), '-I', str(module / 'out/ath12k-src/wifi7')],
         'mhi': ['-I', str(module / 'out/mhi-src')], 'qmi': ['-I', str(module / 'out/os-src')]}
trees.update({name: ['-I', str(module / 'out' / name)] for name in ('mac80211', 'cfg80211')})
trees['generated'] = trees['cfg80211']
trees['crypto'] = ['-I', str(module / 'shim/crypto'), '-I', str(module / 'out/crypto')]

jobs = []
for line in (module / 'tools/sources.txt').read_text().splitlines():
    line = line.strip()
    if not line or line.startswith('#'):
        continue
    tree, _, name = line.partition(':') if ':' in line else ('', '', line)
    if tree == 'ath12k':
        src = module / 'out/ath12k-src' / name
        if name in ('qmi.c', 'dp_rx.c') and sys.argv[3:] == ['--nx729j']:
            generated = out / 'nx729j' / name
            generated.parent.mkdir(exist_ok=True)
            source = src.read_text()
            generated.write_text(nx729j_rx_align(source) if name == 'dp_rx.c'
                                 else nx729j_qmi_runtime(nx729j_qmi(source)))
            src = generated
    elif tree == 'mhi':
        src = module / 'out/mhi-src' / name
    elif tree == 'qmi':
        src = module / 'out/os-src' / name
        if name == 'qmi_interface.c' and sys.argv[3:] == ['--nx729j']:
            generated = out / 'nx729j/qmi_interface.c'
            generated.parent.mkdir(exist_ok=True)
            generated.write_text(nx729j_qmi_interface(src.read_text()))
            src = generated
    elif tree in ('mac80211', 'cfg80211', 'crypto'):
        src = module / 'out' / tree / name
    elif tree == 'generated':
        src = module / 'out' / name
    else:
        src = module / name
    obj = out / (('w7_' if '/wifi7/' in str(src) else tree + '_' if tree else '') + src.stem + '.o')
    extra = trees.get(tree, trees['ath12k'] if name.startswith('src/') else [])
    if name.startswith('src/nw_cfg80211_') or name == 'src/nw_awdl_bridge.c': extra = trees['cfg80211']
    if name == 'src/nw_fils.c': extra = trees['mac80211']
    if name == 'src/nw_crypto_mac80211.c': extra = trees['crypto'] + trees['mac80211']
    if tree == 'crypto' and name == 'aes-siv.c':
        extra = [*extra, '-Daes_siv_encrypt=nw_aes_siv_encrypt', '-Daes_siv_decrypt=nw_aes_siv_decrypt']
    jobs.append((src, obj, extra))

def build(job):
    src, obj, extra = job
    raw_obj = raw / obj.name
    dependencies = raw_obj.with_suffix('.d')
    identity = raw_obj.with_suffix('.inputs.json')
    command = [clang, '-c', *extra, *flags, '-MD', '-MF', str(dependencies), str(src), '-o', str(raw_obj)]
    if raw_obj.exists() and identity.exists():
        record = json.loads(identity.read_text())
        if record.get('schema') == 1 and record.get('command') == command and record.get('object_sha256') == hashlib.sha256(raw_obj.read_bytes()).hexdigest() and all(
            Path(path).is_file() and hashlib.sha256(Path(path).read_bytes()).hexdigest() == digest
            for path, digest in record.get('dependencies', {}).items()):
            return raw_obj
    r = subprocess.run(command, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stderr)
        raise SystemExit(f'compile failed: {src}')
    obj.with_suffix('.command.json').write_text(json.dumps(command) + '\n')
    header_paths = shlex.split(dependencies.read_text().replace('\\\n', '').partition(':')[2])
    identity.write_text(json.dumps({'schema': 1, 'command': command, 'object_sha256': hashlib.sha256(raw_obj.read_bytes()).hexdigest(),
        'dependencies': {str(Path(path).absolute()): hashlib.sha256(Path(path).read_bytes()).hexdigest() for path in header_paths}}, sort_keys=True) + '\n')
    return raw_obj

with ThreadPoolExecutor(8) as pool:
    raw_objects = list(pool.map(build, jobs))

# The module's global names (sock_release, kernel_sendmsg, ...) are common in a kernel: give every one the prefix nwk_ except the entry points the board uses.
keep = {'_nw_wifi_start', '_nw_wifi_step', '_nw_wifi_stop', '_nw_wifi_stats', '_nw_wifi_set_events', '_nw_wifi_scan',
        '_nw_wifi_scan_frequencies', '_nw_wifi_bss_count',
        '_nw_wifi_bss_get', '_nw_wifi_connect', '_nw_wifi_disconnect', '_nw_wifi_teardown_pending', '_nw_wifi_tx', '_nw_wifi_status_get', '_nw_wifi_where',
        '_nw_wifi_power',
        '_nw_wifi_tx_packet', '_nw_wifi_tx_packet_ex', '_nw_wifi_link_state', '_nw_wifi_diag_summary', '_nw_wifi_country_get',
        '_nw_wifi_tx_reasons', '_nw_wifi_buffer_stats_get', '_nw_wifi_buffer_pool_configure', '_nw_wifi_buffer_pool_trim',
        '_nw_wifi_irq_mode', '_nw_wifi_irq_pending', '_nw_wifi_wait_ms', '_nw_wifi_poll',
        '_nw_wifi_m3_request', '_nw_wifi_m3_state'}
keep.update({'_nw_wifi_control_transport_set', '_nw_wifi_control_attach', '_nw_wifi_control_detach',
             '_nw_wifi_control_receive', '_nw_wifi_control_writable', '_nw_wifi_control_stats_get'})
keep.update({'_nw_wifi_awdl_set_events', '_nw_wifi_awdl_configure', '_nw_wifi_awdl_tx',
             '_nw_wifi_awdl_status_get', '_nw_wifi_awdl_set_chanseq', '_nw_wifi_awdl_sleep_quiesce',
             '_nw_wifi_awdl_tx_action', '_nw_wifi_awdl_set_service_tlvs', '_nw_awdl_diag_rxcfg'})
keep.add('_nw_wifi_set_platform')
objs = [o for _, o, _ in jobs]
names = set()
llvm = Path(subprocess.run(['brew', '--prefix', 'llvm'], check=True, capture_output=True, text=True).stdout.strip()) / 'bin'
for o in raw_objects:
    r = subprocess.run([str(llvm / 'llvm-nm'), '-g', '--defined-only', str(o)], check=True, capture_output=True, text=True)
    for line in r.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] not in keep:
            names.add(parts[2])
mapping = out / 'rename.txt'
mapping.write_text(''.join(f'{n} _nwk{n}\n' for n in sorted(names)))
for o in objs:
    shutil.copyfile(raw / o.name, o)
    subprocess.run([str(llvm / 'llvm-objcopy'), f'--redefine-syms={mapping}', str(o)], check=True)
(out / 'build-report.json').write_text(json.dumps({
    'runtime': 'mainline', 'legacy_station_linked': False, 'hardware_verified': False,
    'objects': [{'path': str(obj), 'source': str(src), 'source_sha256': hashlib.sha256(src.read_bytes()).hexdigest(),
                 'object_sha256': hashlib.sha256(obj.read_bytes()).hexdigest()} for src, obj, _ in jobs],
    'source_identity': json.loads((module / 'out/source-identity.json').read_text()),
    'flags': flags,
}, indent=2) + '\n')
for o in objs:
    print(f'OBJ {o}')
