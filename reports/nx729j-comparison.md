# 红魔 8 Pro 与小米 Pad 6S Pro 的 macOS 适配对照

两者都使用 SM8550、Adreno 740 和 macOS 27.3（26C5035r）。小米列来自 [UniXNU-sheng v1.0.0 发布说明](https://github.com/UniXNU/UniXNU-sheng/releases/tag/v1.0.0)和[上游 macOS 功能表](https://github.com/UniXNU/UniXNU-sheng/blob/82b9ecf61bb4509fd69581cc8e160cc4a2e81272/README.zh-CN.md#硬件与特性状态-macos-273)，没有在这里复测小米。红魔列以[这台 12 GB / 256 GB 样机的记录](nx729j-build.md)为准。主机测试和驱动源码不计为真机可用。

| 功能       | 小米 Pad 6S Pro 上游报告                          | 红魔 8 Pro 目前进度                                                                                                          |
| -------- | ------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------- |
| 启动和存储    | 多核、UFS 根卷、持久化 APFS                          | 真机已从 UFS 进入 Finder 桌面，保留账户跨次登录，仍需冷启动和长期负载测试                                                                            |
| 显示与 GPU  | NativeMetal、DPU 硬件直出、120 Hz、硬件同步、背光         | 红魔签名 A740 固件可出图，等待 GPU 完成后闪烁改善，顶部胶囊已消失。原生 2480×1116 横屏、2×、CPU 旋转复制可用。控制中心可短时硬件调光，25 次写入后停用，修复待上机。DPU 直出、120 Hz 待验证                                          |
| 输入       | Novatek 触摸、键盘套、USB 和蓝牙键鼠                    | GT9916R 直触、音量提示、桌面双音量快捷键、[电源键短按熄屏和唤醒](nx729j-build.md#电源键与显示器唤醒)均已实测。熄屏依赖登录助手，深度休眠待适配。 |
| 网络       | WCN7850 双频 Wi-Fi、AWDL、USB 网卡，AirDrop 限所有人模式 | 自动连接 2.4 GHz 热点和 SSH 可用。[复测仍有间歇丢包](nx729j-build.md#无线链路复测)，暂缓调参。5 GHz、AWDL、AirDrop 未验证。 |
| 蓝牙       | HCI、音频和 HID                                 | [UART14 和固件核验](nx729j-bt-next.md)通过主机模拟与 46 份本地固件检查。真机只见 HCI 类，未见传输设备，尚未配对                                                                        |
| 电源       | 电量、充电管理、温控、休眠和电源键唤醒                         | 温度和 USB 受电、拔线切换电池供电已验证。USB 直连时 SCPQ 报 disabled。7 份基础设备树均显示 ADSP 与 PCIe0 共用 XO。[共享请求、中断和 PDC6 查询](nx729j-build.md#下一版按需硬件查询)、TCS1 清理和[独立 USB 输入读数](nx729j-build.md#usb-输入与电池电流)通过模拟。未启动 ADSP，暂无电量、电池电流、主动温控和深度休眠。 |
| 声音       | 内置扬声器、SoundWire 麦克风                         | ADSP 尚未在此机启动，扬声器和麦克风关闭。红魔使用 WCD9385 和 TFA98xx，不能沿用小米 CS35L43 参数                                                        |
| USB 和外接屏 | DWC3、OTG、USB-C DP 热插拔                       | 电脑直连时 CC1、CC2 均能识别受电。Hub 和空口读数不稳。已核对 [GPIO90/91 和 DP AUX](nx729j-typec.md)，UCSI 与 HPD 失效处理待上机。未验证对外供电、USB 主机、DP 或 HDMI 输出。 |
| 其他       | 视频硬解、环境光、可选指纹、虚拟摄像头及多项 Apple 服务             | 均未在此机验证。相机保持关闭，以前启用时曾在启动中黑屏。小米的虚拟摄像头也不能证明实体镜头可用                                                                        |

## 账户差异

小米发布说明提到预置账户及软件密钥袋。其 v1.0.0 推荐的[核心版本](https://github.com/UniXNU/UniXNU/tree/24d4779e28a6536f18d42bdcb1ea5ce8f5a09009)和[红魔当前核心](https://github.com/UniXNU/UniXNU/tree/0531d414fd04dcf60a3019e6e247547c8b33a326)都引用同一版 AppleKeyStoreState（`f08daaacce`），生成 Data 的 `scripts/make-macos-data-seed.py` 文件对象也相同（`4fa17ead20`）。两者的构建参数及现有账户状态可以不同。小米默认登录流程不能证明这台手机可以改密。

原账户最初改密返回 general failure。仅在当前账户手动应用[兼容策略](nx729j-build.md#账户与-data)后，已用 `passwd` 成功改密并以新密码登录 SSH。未处理其他账户。上游[账户管理提案](https://github.com/UniXNU/UniXNU/pull/429)和[每用户密钥袋提案](https://github.com/UniXNU/AppleKeyStoreState/pull/11)仍有系统设置方面的限制。[合并内核验证](nx729j-build.md#锁屏设置读写)已恢复锁屏设置页。「永不」已跨重启保存。正常熄屏后短按免密回桌面，主动锁定仍需密码。尚未复测设置界面来回改写和改密。

## 红魔主线 Linux 的参考范围

对照 [UniXNU-sheng 源码](https://github.com/UniXNU/UniXNU-sheng/tree/698dc1a5cccd17b966b98baf5c7697938208160d)、[KFCheems 的 NX729J 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts)及两份第三方 HyperOS 移植包。Linux 的结果仅用于确定接线和协议。以下功能要在 macOS 上单独验证。

| 硬件         | 红魔依据                                                                                                                                                                                                                                          | 对移植的影响                                                                           |
| ---------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------- |
| 电量和 USB 供电 | [PMIC GLINK 研究](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/docs/BYPASS_CHARGING_REVERSE_ENG.md)记录了接线时仍可放电，放电电流为负                                                                         | 独立上报 USB 在线、充电状态和有符号电流。只查电量，不设电流和旁路供电                                            |
| 蓝牙         | UART14，GPIO76–79，最高 3.2 Mbaud。新包 7 份基础设备树均指定 WLAN_EN 80、BT_EN 81、BT_SW_CTRL 82、WLAN_SW_CTRL 83                                                                                                                                                | Linux 在蓝牙默认组设置 GPIO83 下拉。不能由组名判定信号归属。共享供电、DMA 和中断所有权仍需验证                         |
| 显示         | [RM692H0 补丁](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/patches/0005-drm-panel-rm692e5-add-nx729j-rm692h0-support.patch)使用单 DSI、DCS 0x51，最大亮度码 3515。新包匹配的 MTP 覆盖层含两套 1116×2480 时序 | Linux 补丁给出 60 Hz，新包还列出 120 Hz。R5 使用 CPU 旋转和固定软件时钟，实际刷新率待测。不要套用平板的双路 DSI 和 I²C 背光 |
| 音频         | WCD9385 复位 GPIO108，SoundWire 1/2。新包列出 TFA98xx 的 I²C 地址 0x34 和 0x35                                                                                                                                                                            | 先验证 ADSP 和音频服务，再测耳机与麦克风。扬声器需要红魔功放配置和保护参数，Linux 下发现 I²C 设备不足以确认能安全播放              |
| 风扇         | 主线使用 PM8550 LPG 通道 3、25 kHz PWM，GPIO174 测转速                                                                                                                                                                                                   | [GPIO174](nx729j-fan.md) 实机两次为 0x801，归属 EGPIO。新增 PWM 只读测量待上机。转速和调速未实现                                                |

## 电源键、竞技拨键与肩键

| 部件 | 依据 | 移植和验证顺序 |
| --- | --- | --- |
| 电源键 | [红魔轮询](../package/NxButtonPoll.inc)通过 PMK8550 PON 采样，[按键过滤](../package/NxKeyFilter.h)去抖 20 ms。小米的[睡眠实现](macos-sleep-wake.md)还要求中断唤醒和平台休眠 | 短按熄屏、再按唤醒以及长按约 1.5 秒松开弹出菜单、取消均已验证。未实测菜单关机或重启。侧键轮询和休眠中断分开验收。 |
| 竞技拨键 | 厂商树 game_sw 使用 GPIO17 和 GPIO85，去抖 30 ms。[同机 Linux](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-gamesw.c#L225-L286) 使用 50 ms，按顺序读到 0/1 为竞技、1/0 为普通 | [只读采样](nx729j-game.md)真机观察到上、下、上，尚未绑定操作。新增逆序复读待上机。 |
| 左右肩键 | [同机设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L814-L850)和厂商树指向两颗 AW9620x。左侧在 I²C8，0x12，IRQ 62。右侧在 I²C Hub 3，0x13，IRQ 63。新版移植包中两份 AW96205 配置均为 802 字节，内容一致 | [只读协议与引脚核对](nx729j-game.md)已通过主机模拟，仍需核对两条总线的芯片 ID 和基线。肩键、双马达及 RGB 尚未启用。 |
| 其他输入 | 厂商设备树列出 goodix,fingerprint 和 sec-nfc@27 | 目前只确认了器件线索。指纹需要系统认证接口，NFC 需要先确认总线和中断。 |

## 验证顺序

1. 51915412836 已验证屏幕外形、原账户登录、ADSP 固件布局及 ARC 档位。未改密时也出现过一次验证器创建失败，原因待定。
2. 以两项菜单日常版作为回退版本。进入第 1 项 macOS 复测直触、UFS、Wi-Fi 和 SSH，保持相同热点条件记录延迟。第 2 项是关机。
3. [联网电池实验](nx729j-build.md#两项菜单实测与无线回退)单独打包。在验证 Wi-Fi、SSH、共享供电、时钟及带宽后再手动启动采样。若断网，使用 fastboot 恢复日常版后取上一轮记录。充电控制、音频功放和休眠分开验证。
4. 依据[红魔主线设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts)核对 RM692H0 内屏、亮度和唤醒，再推进硬件直出。沿用已验证的 CPU 复制路径作为回退。
