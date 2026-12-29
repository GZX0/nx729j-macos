# 红魔 8 Pro · NX729J · UniXNU

**红魔 8 Pro（NX729J，12 GB / 256 GB）已经登录 macOS 27.3（26C5035r）横屏桌面。** 当前[两项菜单](reports/nx729j-build.md#日常镜像的两项菜单)第 1 项为 macOS，第 2 项为关机。实测原生 2480×1116 像素，2× 缩放后桌面为 1240×558 点。内屏可直接点按，桌面上双音量键调出辅助功能面板。配合登录助手已验证短按电源键熄屏和唤醒。

[51915412836 实机记录](reports/nx729j-build.md#固件与账户联合检查)已确认横屏桌面顶部的黑色胶囊消失，OLED 和圆角设置保留。两份 ADSP 固件布局与供电档位预检通过。尚未启动 DSP，电量和充电状态没有显示。USB 主机、蓝牙和相机保持关闭。

原账户已经通过[单账户兼容修复](reports/nx729j-build.md#账户与-data)完成改密，使用新密码重新登录 SSH 成功。重启后已自动登录。启用 AppleKeyStore 后[锁屏设置页](reports/nx729j-build.md#锁屏设置读写)已恢复，选择「永不」仍回到「立即」。实测熄屏再唤醒需要密码。仓库不含个人账户和设备专用镜像。

**两项菜单的 macOS 已实测自动连接 2.4 GHz 热点并启动 SSH。** [无线复测](reports/nx729j-build.md#无线链路复测)仍有间歇性丢包，5 GHz 和 AWDL 未验证。文档中的其他菜单序号仅适用于相应的旧镜像。

电脑可通过 [SSH 工具](scripts/nx729j-live.py)查看已有接口。新增的[电池资源与竞技拨键查询](reports/nx729j-build.md#下一版按需硬件查询)还需更新内核。保持 DSP 关闭即可收集这些信息。Wi-Fi 与 DSP 同时工作尚未验证。参见[与小米 Pad 6S Pro 和红魔主线 Linux 的对照](reports/nx729j-comparison.md)。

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

