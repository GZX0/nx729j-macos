# 红魔 8 Pro · NX729J · UniXNU

**红魔 8 Pro（NX729J，12 GB / 256 GB）已经登录 macOS 27.3（26C5035r）横屏桌面。** 当前[两项菜单](reports/nx729j-build.md#日常镜像的两项菜单)第 1 项为 macOS，第 2 项为关机。实测原生 2480×1116 像素，2× 缩放后桌面为 1240×558 点。内屏可直接点按，桌面上双音量键调出辅助功能面板。配合登录助手已验证短按电源键熄屏和唤醒。

**当前回退版本为 d0eb069。** [70e0d69 的本地配对和回读](reports/nx729j-build.md#本地配对与回读)已完成，尚待真机确认。后续几份黑屏包仍带平板 A740 固件，详见[12 份文件的核对](reports/black-screen-live-2027-01-02.md#12-份本地文件的交叉核对)。能登录 SSH 或取得面板亮度值都不足以确认出图。

原账户已通过[单账户兼容修复](reports/nx729j-build.md#账户与-data)改密并重新登录 SSH。AppleKeyStore 启动后锁屏设置页恢复，后续版本已实测自动登录、闲置 10 分钟熄屏、普通唤醒直接回桌面、手动锁定仍需密码。仓库不含个人账户和设备专用镜像。

**两项菜单的 macOS 已实测自动连接 2.4 GHz 热点并启动 SSH。** [无线复测](reports/nx729j-build.md#无线链路复测)仍有间歇性丢包，5 GHz 和 AWDL 未验证。文档中的其他菜单序号仅适用于相应的旧镜像。

电脑可通过 [SSH 工具](scripts/nx729j-live.py)查看内屏、GPU、供电和 USB 状态。[d0eb069 一线通实测](reports/nx729j-online-d0eb069.md)时 ADSP、GLINK、Wi-Fi、UCSI 和电量上报能同时工作。显示器可供电，方向、数据角色和 DP 四通道通知均有记录。主机检查停在供电阶段，尚未枚举 Hub 或键鼠，也未验证 USB 3 和外屏画面。后续一次电量服务启动超时，仍需验证开机自启。参见[红魔与其他 UniXNU 项目的对照](reports/nx729j-reference-plan-2027-01-02.md)。

本次使用配套的 UFS 安装、原有 Data、单 GPU 队列及机主本地提供的红魔 A740 签名固件。见[复现图形启动](reports/nx729j-build.md#红魔图形启动)和[对照记录](reports/nx729j-pe.md#红魔图形启动实测)。普通 Actions 菜单和早期诊断镜像不包含这套组合。请勿混用其他设备或安装的镜像。

- [构建与启动诊断](reports/nx729j-build.md)
- [Linux PE 与 USB 日志读取](reports/nx729j-pe.md) 用于在下一次启动时读取 XNU 已保存的内核消息。
- [GitHub Actions](.github/workflows/package.yml) 默认运行 Linux 菜单测试。仅含关机和重启两个选项，无需 Apple 系统文件。
- 选择 `install` 构建加密的 UFS 启动包和系统卷。可用 `macos` 或 `root` 单独构建其中一项。详见上方构建说明。请勿将 payload.img 写入 userdata。
- 已有 192 GiB Data 的日常系统使用 `target=kernel` 和 `screen_settings=true`。[配对步骤](reports/nx729j-build.md#本地配对与回读)要求同一次构建的内核及旋转程序、原有 R5 容器和红魔 GPU 固件。只生成一份镜像并从磁盘回读核对。早期 51297977621 测试流程使用不同的底包。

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

