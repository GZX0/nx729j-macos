# 红魔 8 Pro 与小米 Pad 6S Pro 的 macOS 适配对照

两者都使用 SM8550、Adreno 740 和 macOS 27.3（26C5035r）。小米列来自 [UniXNU-sheng v1.0.0 发布说明](https://github.com/UniXNU/UniXNU-sheng/releases/tag/v1.0.0)和[上游 macOS 功能表](https://github.com/UniXNU/UniXNU-sheng/blob/82b9ecf61bb4509fd69581cc8e160cc4a2e81272/README.zh-CN.md#硬件与特性状态-macos-273)，没有在这里复测小米。红魔列以[这台 12 GB / 256 GB 样机的记录](nx729j-build.md)为准。主机测试和驱动源码不计为真机可用。

| 功能 | 小米 Pad 6S Pro 上游报告 | 红魔 8 Pro 目前进度 |
| --- | --- | --- |
| 启动和存储 | 多核、UFS 根卷、持久化 APFS | 真机已从 UFS 进入 Finder 桌面，保留账户跨次登录，仍需冷启动和长期负载测试 |
| 显示与 GPU | NativeMetal、DPU 硬件直出、120 Hz、硬件同步、背光 | 红魔签名 A740 固件可出图，等待 GPU 完成后闪烁改善，顶部胶囊已消失。横屏由 CPU 旋转复制，未实现 DPU 直出、亮度控制或验证 120 Hz |
| 输入 | Novatek 触摸、键盘套、USB 和蓝牙键鼠 | GT9916R 直接点按、音量键和双键调辅助功能键盘已实测，多指与唤醒未验证 |
| 网络 | WCN7850 双频 Wi-Fi、AWDL、USB 网卡，AirDrop 限所有人模式 | 还不能联网。A17 固件本机校验通过，PCIe0 和 PHY 仍断电，GPIO3 时钟路由不符。Windows OpenSSH 已通过模拟串口和 USBMux 回环测试，未连到手机 |
| 蓝牙 | HCI、音频和 HID | UART14 引脚已有快照，Hamilton 补丁和 NVM 已在电脑校验，控制器未启动 |
| 电源 | 电量、充电管理、温控、休眠和电源键唤醒 | 电量和充电状态未显示，休眠、主动温控策略未开。新增服务就绪检查只经过主机测试和内核编译 |
| 声音 | 内置扬声器、SoundWire 麦克风 | ADSP 尚未在此机启动，扬声器和麦克风关闭。红魔使用 WCD9385 和 TFA98xx，不能沿用小米 CS35L43 参数 |
| USB 和外接屏 | DWC3、OTG、USB-C DP 热插拔 | macOS USB 关闭。Linux PE 能取日志，不能据此推断 macOS 支持 OTG 或 DP |
| 其他 | 视频硬解、环境光、可选指纹、虚拟摄像头及多项 Apple 服务 | 均未在此机验证。相机保持关闭，以前启用时曾在启动中黑屏。小米的虚拟摄像头也不能证明实体镜头可用 |

## 账户差异

小米发布说明提到预置账户及软件密钥袋。其 v1.0.0 推荐的[核心版本](https://github.com/UniXNU/UniXNU/tree/24d4779e28a6536f18d42bdcb1ea5ce8f5a09009)和[红魔当前核心](https://github.com/UniXNU/UniXNU/tree/0531d414fd04dcf60a3019e6e247547c8b33a326)都引用同一版 AppleKeyStoreState（`f08daaacce`），生成 Data 的 `scripts/make-macos-data-seed.py` 文件对象也相同（`4fa17ead20`）。两者的构建参数及现有账户状态可以不同。小米默认登录流程不能证明这台手机可以改密。

原账户可登录。改密返回 general failure，新用户无法登录。两个账户都未持有 Secure Token。上游[账户管理提案](https://github.com/UniXNU/UniXNU/pull/429)和[每用户密钥袋提案](https://github.com/UniXNU/AppleKeyStoreState/pull/11)仍有系统设置方面的限制。保留可登录账户，用[手动诊断](nx729j-build.md#固件与账户联合检查)区分策略拒绝、创建凭据失败和 APFS 解锁记录错误。

## 验证顺序

1. 51915412836 已验证屏幕外形、原账户登录、ADSP 固件布局及 ARC 档位。未改密时也出现过一次验证器创建失败，原因待定。
2. 无线优先。保护 UFS 共享电源，验证电压、休眠时钟和复位顺序。确认 PCIe0 的端点型号和板号后再启动匹配的驱动。无线 SSH 需先验证 DHCP 和双向收发。USB 串口方案可独立调试，无需 Wi-Fi 或 OTG。
3. 单独验证 ADSP 启动、QRTR 服务发现、PMIC 的电量和充电状态，再接 macOS 电源服务。充电控制、音频功放和休眠分开验证。
4. 依据[红魔主线设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts)核对 RM692H0 内屏、亮度和唤醒，再推进硬件直出。沿用已验证的 CPU 复制路径作为回退。
