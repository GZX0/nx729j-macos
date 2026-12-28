# 红魔 8 Pro · NX729J · UniXNU

**红魔 8 Pro（NX729J，12 GB / 256 GB）已经登录 macOS 27.3（26C5035r）横屏桌面。** 机主在[横屏版](reports/nx729j-build.md#横屏与直触对照)看到了 Finder、Dock 和系统设置。可用内屏直接点按，短按双音量键调出辅助功能面板，再选择屏幕键盘。菜单第 2 项为放大横屏，第 3 项为原生横屏，USB 接口朝右。具体实测档位未记录。

[51915412836 实机记录](reports/nx729j-build.md#固件与账户联合检查)已确认横屏桌面顶部的黑色胶囊消失，OLED 和圆角设置保留。两份 ADSP 固件布局与供电档位预检通过。尚未启动 DSP，电量和充电状态没有显示。USB 主机、蓝牙和相机保持关闭。

原账户已经通过[单账户兼容修复](reports/nx729j-build.md#账户与-data)完成改密，使用新密码重新登录 SSH 成功。尚未验证其他账户、重启后的自动登录和登录钥匙串。R5 的锁屏设置页会崩溃，已准备[单独的第 5 项](reports/nx729j-build.md#r5-锁屏面板测试)验证服务注册。尚未确认唤醒免密。仓库不含个人账户和设备专用镜像。

**[R5 第 2 项](reports/nx729j-build.md#wcn7850-与远程调试)已在真机连上 2.4 GHz 热点，取得 DHCP 地址并完成 SSH 登录。** 有过数秒延迟和丢包，尚未验证长期稳定性、5 GHz 关联或 AWDL。第 4 项使用另一套无线固件，未实测。第 1、3 项关闭无线。上述横屏版和早期 USB 版的菜单编号仅适用于各自镜像。

现有 R5 支持从电脑[在线读取无线状态](scripts/nx729j-live.py)。打包时可选[开机启用 SSH](reports/nx729j-build.md#r5-开机启用-ssh)，该设置待真机重启验证。后续源码提供[保留 Wi-Fi 的手动电池测试项](reports/nx729j-build.md#独立电池测试项)，可在 SSH 登录后启动采样，掉线时可尝试在下次联网启动读取上轮记录。此项与输入计数尚未刷入真机，Wi-Fi 与 DSP 能否同时稳定工作仍待验证。参见[与小米 Pad 6S Pro 和红魔主线 Linux 的对照](reports/nx729j-comparison.md)。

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

