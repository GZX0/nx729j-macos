# 红魔 8 Pro · NX729J · UniXNU

**红魔 8 Pro（NX729J，12 GB / 256 GB）已显示 macOS 27.3（26C5035r）登录画面，机主确认内置触摸能移动光标和单击。** 在[触摸版](reports/nx729j-build.md#内置触摸)的 UniXNU 菜单选择第 2 项 **macOS - GT9916R log**。操作方式类似触控板，单指滑动移动指针，轻点在当前指针位置单击。第 1 项关闭触摸。旧图形版 **macOS - NX729J GPU log** 可用于回退。

当前触摸版关闭 USB 主机、摄像头和无线网络。[无线状态检查](reports/nx729j-build.md#wcn7850-与远程调试)为独立诊断版本，未验证联网。尚未验证登录后的桌面、重复冷启动或长期稳定性。

本次使用配套的 UFS 安装、原有 Data、单 GPU 队列及机主本地提供的红魔 A740 签名固件。见[复现图形启动](reports/nx729j-build.md#红魔图形启动)和[对照记录](reports/nx729j-pe.md#红魔图形启动实测)。普通 Actions 菜单和早期诊断镜像不包含这套组合。请勿混用其他设备或安装的镜像。

- [构建与启动诊断](reports/nx729j-build.md)
- [Linux PE 与 USB 日志读取](reports/nx729j-pe.md) 用于在下一次启动时读取 XNU 已保存的内核消息。
- [GitHub Actions](.github/workflows/package.yml) 默认运行 Linux 菜单测试。仅含关机和重启两个选项，无需 Apple 系统文件。
- 选择 `install` 构建加密的 UFS 启动包和系统卷。可用 `macos` 或 `root` 单独构建其中一项。详见上方构建说明。请勿将 payload.img 写入 userdata。
- 已有安装可用 [kernel 目标](reports/nx729j-build.md#已有安装的内核更新) 只编译内核，保留原有 Data 种子。当前本地重打包脚本限定原始构建 51297977621。

## 上游参考资料

以下为原始 sheng 设备说明。设备名称、成功记录和安装步骤只适用于小米平板。

# UniXNU sheng

Device support for Xiaomi Pad 6S Pro 12.4, codename `sheng`, with Qualcomm
SM8550. The device profile selects
[UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common). One
branch builds every OS profile; `--os 17|26|27` picks the target (the 27
profile is the one under active maintenance).

## Structure

| Path | Contents |
| --- | --- |
| `porting.toml` | Subsystem inputs, findings, evidence and completion criteria |
| `board.toml` | Device configuration and component selection |
| `feeds.toml` | Pinned SoC source |
| `configs/sheng_defconfig` | Device kernel settings |
| `dts/sheng.dts` | Memory, CPU selection, and peripheral configuration |
| `patches/xnu/series` | Board patches |
| `proprietary-files.txt` | Firmware input paths |
| `package/` | Device policy, display, input, and diagnostics |
| `scripts/` | Device build and inspection tools |

`Adreno740` and `AdrenoMetal` provide the GPU implementation. Shared GMU,
command database, and GPU SMMU operations are in the SoC repository's
`Sm8550Platform` kit. sheng supplies GPU votes, signed ZAP firmware,
reserved memory, and display integration. GPU initialization uses the
staged platform build. The hardware DTS contains GPU resources; the ADT
exports nodes with `unixnu,adt-name`.

`ShengUfs` includes the device's storage and persistence policy.
`ShengHidInput` and `ShengNovatekTouch` provide the input integration.
`QcomGeniSpi` provides the shared SPI controller interface.
`Ath12kWifi` supplies the Wi-Fi stack through board PCIe, MSI, DMA,
and network interfaces. The payload volume is 208 MiB. The device selects
sRGB display properties and a 120 Hz display timing request.

## Development record

Maintain [porting.toml](porting.toml) with every subsystem change. It records
hardware, configuration, procedures, findings, evidence and completion criteria.
The [device page](https://unixnu.com/devices/sheng) renders this record.
Maintainers and agents follow the [same guide](https://unixnu.com/porting/records).
The required `Porting record` CI check validates structure, component coverage
and updates to findings or evidence for changed code.

This repository owns the ShengUfs, ShengHidInput, ShengNovatekTouch and
ShengPreflight submodules. Shared components come from the selected profiles
and UniXNU catalog. Read the [UFS guide](https://unixnu.com/porting/ufs) before
changing storage resources or policy.

## Build

One command from this repository builds everything: dependencies, preflight,
patches, kernel, package, firmware, payload, boot image and the manifest.

```sh
UNIXNU_UNIQUE_CHIP_ID=<8 hex digits> scripts/package.sh --os 27 --uefi ../uefi-sheng
```

- The firmware inputs come from the official fastboot archive pinned in
  `board.toml` `[firmware.image]`: the preflight downloads it with concurrent
  HTTP ranges, keeps only the porting inputs, deletes the archive and
  generates the `Binaries/sheng` modules the firmware volume builds from.
  Extracted firmware lives in no repository.
- `UNIXNU_UNIQUE_CHIP_ID` is the platform seed of the device, 8 hex digits.
  It is baked into the images and stays out of every repository.
- The kernelcache, trust caches and OS volumes come from the IPSW the OS
  profile pins; the generated GPU headers come from the pinned sources the
  kernel archives fetch.
- Outputs land under `out/sheng/<profile>/<config>/` of the UniXNU checkout:
  `boot/boot.img`, `payload/payload.img`, `kernel/kernel.macho` and
  `package.manifest.json`.
- `--check` stops after deps, preflight and patches; `--no-deps` skips
  fetching on a machine whose sources are already pinned.

See the [packaging script](https://unixnu.com/porting/packaging) page for the
fixed steps, the board.toml keys and the verification the run performs.

