#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Run from the parent of the pinned port and device checkouts.
set -euo pipefail
here=$(realpath "$(dirname "$0")")
cd port
export WORK=$PWD ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
out=$PWD/out
mkdir -p "$out" stock_dtb
aarch64-linux-gnu-gcc -Os -static -Wall -Wextra -Werror "$here/init.c" -o "$out/pe-init"
cat > "$out/init.list" <<EOF
dir /dev 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
nod /dev/console 0600 0 0 c 5 1
file /init $out/pe-init 0755 0 0
EOF
cp kernel/config/nx729j_server_defconfig "$out/.config"
cfg=(linux/scripts/config --file "$out/.config")
cmd="rdinit=/init console=tty0 loglevel=7 panic=0 clk_ignore_unused pd_ignore_unused regulator_ignore_unused"
# DRM=m limits the SM8550 combo PHY to a module. PE uses FB_SIMPLE and
# contains no modules. The controller needs the PIPE clock even at USB2 speed.
"${cfg[@]}" -e BLK_DEV_INITRD --set-str INITRAMFS_SOURCE "$out/init.list" -e INITRAMFS_FORCE \
    --set-str CMDLINE "$cmd" -e CMDLINE_FORCE \
    -e DEVTMPFS -e USB_CONFIGFS -e USB_CONFIGFS_ACM -e USB_CONFIGFS_ECM -e USB_CONFIGFS_RNDIS -e USB_DWC3 -d USB_DWC3_HOST -d USB_DWC3_DUAL_ROLE -e USB_DWC3_GADGET -e USB_DWC3_QCOM \
    -e SCSI_UFS_QCOM -e BLK_DEV_SD -e EFI_PARTITION -e NVMEM_REBOOT_MODE \
    -d DRM -e TYPEC -e PHY_SNPS_EUSB2 -e PHY_QCOM_EUSB2_REPEATER -e PHY_QCOM_QMP_COMBO -e PHY_QCOM_QMP_UFS \
    -d DEBUG_INFO_BTF -e DEBUG_INFO_NONE -d LOCALVERSION_AUTO
make -C linux O="$out" olddefconfig
for name in INITRAMFS_FORCE DEVTMPFS USB_CONFIGFS_ACM USB_CONFIGFS_ECM USB_CONFIGFS_RNDIS USB_DWC3 USB_DWC3_GADGET USB_DWC3_QCOM PHY_SNPS_EUSB2 \
  PHY_QCOM_EUSB2_REPEATER PHY_QCOM_QMP_COMBO PHY_QCOM_QMP_UFS FB_SIMPLE SCSI_UFS_QCOM BLK_DEV_SD EFI_PARTITION; do
  grep -Fx "CONFIG_$name=y" "$out/.config"
done
cp "$out/.config" "$out/pe.config"
dt=linux/arch/arm64/boot/dts/qcom
python3 - "$dt/nx729j-pe.dts" <<'PY'
from pathlib import Path
import sys
root = Path('kernel/dts')
small = (root/'sm8550-nubia-nx729j-min.dts').read_text()
full = (root/'sm8550-nubia-nx729j.dts').read_text()
# Retain peripheral-only USB and the minimal tree. Take the matching UFS
# supplies and board regulators from the storage-enabled device tree.
def node(text, name):
    start = text.index('&' + name + ' {')
    return text[start:text.index('\n};', start)+3]
small = small.replace(node(small, 'apps_rsc'), node(full, 'apps_rsc'))
small = small.replace('&ice { status = "disabled"; };', '')
for name in ('ufs_mem_hc', 'ufs_mem_phy'):
    small += '\n' + node(full, name) + '\n'
Path(sys.argv[1]).write_text(small)
PY
make -C linux O="$out" -j"$(nproc)" qcom/nx729j-pe.dtb
dtb=$out/arch/arm64/boot/dts/qcom/nx729j-pe.dtb
make -C linux O="$out" -j"$(nproc)" Image
# The pinned shim's host test supplies synthetic dynamic memory and chosen data.
cp "$dtb" stock_dtb/vendor_dtb_2.dtb
sed '/^echo "=== 5\./,$d' shim/build_shimmed_boot.sh > "$out/assemble.sh"
bash "$out/assemble.sh" "$dtb" "$out/unused" "$cmd"
python3 - "$out" <<'PY'
import struct, sys
from pathlib import Path
out = Path(sys.argv[1])
arm = (out/'Image_shimmed').read_bytes()
assert arm[56:60] == arm[0x200038:0x20003c] == b'ARMd'
assert arm[0x40000:0x40004] == bytes.fromhex('d00dfeed')
assert b'nubia,nx729j\0' in arm[0x40000:0x100000]
header = bytearray(4096)
struct.pack_into('<8sIIII', header, 0, b'ANDROID!', len(arm), 0, 0, 1584)
struct.pack_into('<I', header, 40, 4)
boot = header + arm + bytes(-len(arm) % 4096)
assert len(boot) <= 0x6000000
(out/'nx729j-pe.img').write_bytes(boot)
PY
cd "$out"
sha256sum nx729j-pe.img pe.config | tee build.sha256
