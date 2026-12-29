# 红魔 8 Pro 与小米 Pad 6S Pro 的 macOS 适配对照

两者都使用 SM8550、Adreno 740 和 macOS 27.3（26C5035r）。小米列来自 [UniXNU-sheng v1.0.0 发布说明](https://github.com/UniXNU/UniXNU-sheng/releases/tag/v1.0.0)和[上游 macOS 功能表](https://github.com/UniXNU/UniXNU-sheng/blob/82b9ecf61bb4509fd69581cc8e160cc4a2e81272/README.zh-CN.md#硬件与特性状态-macos-273)，没有在这里复测小米。红魔列以[这台 12 GB / 256 GB 样机的记录](nx729j-build.md)为准。主机测试和驱动源码不计为真机可用。

| 功能       | 小米 Pad 6S Pro 上游报告                          | 红魔 8 Pro 目前进度                                                                                                          |
| -------- | ------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------- |
| 启动和存储    | 多核、UFS 根卷、持久化 APFS                          | 真机已从 UFS 进入 Finder 桌面，保留账户跨次登录，仍需冷启动和长期负载测试                                                                            |
| 显示与 GPU | NativeMetal、DPU 硬件直出、120 Hz、硬件同步、背光 | A740 和原生 2480×1116 横屏、2×、CPU 旋转复制可用。已去顶部胶囊。[控制中心调光](nx729j-build.md#后续源码尚未编译和部署)真机在第 25 次写入后停用。主机模拟通过 664 次调光，其中 639 次复核帧间空闲。新逻辑、DPU 直出和 120 Hz 均待实测。 |
| 输入 | Novatek 触摸、键盘套、USB 和蓝牙键鼠 | GT9916R 直触、单指滚动、音量提示、桌面双音量快捷键、[电源键短按熄屏和唤醒](nx729j-build.md#电源键与显示器唤醒)、长按菜单和取消已实测。熄屏依赖登录助手，双指兼容模式和深度休眠未验收。 |
| 网络 | WCN7850 双频 Wi-Fi、AWDL、USB 网卡，AirDrop 限所有人模式 | 自动连 2.4 GHz 和 SSH 已通过。更换接入点后[五轮共 180/180 次收到回复](nx729j-build.md#2026-12-29-切换接入点后的复核与待测改动)。后四轮路径含中转，P95 最高 264 毫秒。此前掉线原因未定。5 GHz、AWDL、AirDrop 未验证。 |
| 蓝牙 | HCI、音频和 HID | [UART14 和固件](nx729j-bt-next.md)已核对 1 份补丁和 45 份板号配置。主机已修正过长板号应答的处理。真机仍缺传输设备，等待电源、UART、IRQ 和 DMA 归属确认，尚未配对。 |
| 电源 | 电量、充电管理、温控、休眠和电源键唤醒 | 直连时由 USB 供电，拔线切回电池。SCPQ 报 disabled。[PDC6 双窗及资源核对](nx729j-build.md#下一版按需硬件查询)已在 52 个读取位置分别模拟两类故障，104 次均停止访问。电量换算和 8 个独立属性已对照 A17。ADSP 未启动，没有实测电量或实际充电电流。 |
| 声音 | 内置扬声器、SoundWire 麦克风 | [WCD9385 双端及功放配置](nx729j-audio-next.md)已核对。移植包的配置目标是两颗 TFA9874，实物版本和校准待查。扬声器、耳机及麦克风均未启用。 |
| USB 和外接屏 | DWC3、OTG、USB-C DP 热插拔 | 电脑直连时 CC1、CC2 均能受电，空口和无外供电 Hub 读数不稳。[Hub 端口复读、速率核验、DP 训练与 HDMI 时序回退](nx729j-typec.md)通过主机模拟。当前 UCSI 离线。未验证 OTG、键鼠枚举、DP 或 HDMI 出图。 |
| 其他       | 视频硬解、环境光、可选指纹、虚拟摄像头及多项 Apple 服务             | 环境光已有主机模拟，以上功能均未在此机验证。相机保持关闭，以前启用时曾在启动中黑屏。小米的虚拟摄像头也不能证明实体镜头可用                                                                        |

## 传感器进度

旧内核已能读 CPU、GPU、DDR 的温度缓存。新版源码按红魔 A17 定义了 41 个芯片测点、8 路机身热敏、9 路电源芯片结温和 3 个告警区。温度换算已对照本地模块。现阶段仅计划观察 ADC 状态和告警，不启用转换、不改阈值。风扇和亮度均没有自动跟随温度或照度。

[传感器服务](nx729j-sensors.md)已核对红魔的注册配置和 9 个 ELF，模拟可查环境光、接近、加速度、角速度、磁场和气压。只有具备真实的共享资源、ADSP 和传感器域回执后才可尝试。模拟中 USB 通知抢占时会保留停采流程，释放失败则隐藏样本。手机仍采用固定横屏和手动亮度。

经 SSH 运行一次 [只读汇总](nx729j-sensors.md#一次-ssh-会话读取缓存)，当前内核返回 7 项可解析的记录。新内核增加手动缓存时间，尚未部署。未取得缓存或服务离线时，无法确定硬件是否装配。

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
| 风扇 | 同机 Linux 使用 PM8550 LPG3、25 kHz PWM，GPIO174 测转速 | [测速](nx729j-fan.md)实机引脚为 0x801，归 EGPIO。原厂与 Linux 的每转脉冲数不一致。五档、两档独立转速校准和失速停机已模拟。未接管 L16B，共享电压冲突未解，手机未调速。 |

## 电源键、竞技拨键与肩键

| 部件 | 依据 | 移植和验证顺序 |
| --- | --- | --- |
| 电源键 | [红魔轮询](../package/NxButtonPoll.inc)通过 PMK8550 PON 采样，[按键过滤](../package/NxKeyFilter.h)去抖 20 ms。小米的[睡眠实现](macos-sleep-wake.md)还要求中断唤醒和平台休眠 | 短按熄屏、再按唤醒以及长按约 1.5 秒松开弹出菜单、取消均已验证。未实测菜单关机或重启。侧键轮询和休眠中断分开验收。 |
| 竞技拨键 | 厂商树 game_sw 使用 GPIO17 和 GPIO85，去抖 30 ms。[同机 Linux](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-gamesw.c#L225-L286) 使用 50 ms，按顺序读到 0/1 为竞技、1/0 为普通 | [只读采样](nx729j-game.md)真机观察到上、下、上，尚未绑定操作。新增逆序复读待上机。 |
| 左右肩键 | [同机设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L814-L850)与厂商配置均指向 AW96205。左侧 I²C8、0x12、IRQ 62，右侧 Hub 3、0x13、IRQ 63。 | [只读识别](nx729j-game.md)只接受 0x20226205。两个马达的候选 ID 为 0x9270，均用 0x5a 但总线不同。实机尚未读取芯片 ID，按压、震动和 RGB 未启用。 |
| 其他输入 | 厂商设备树列出 goodix,fingerprint 和 sec-nfc@27 | 目前只确认了器件线索。指纹需要系统认证接口，NFC 需要先确认总线和中断。 |

## 验证顺序

1. 保留两项菜单的 `bd4cf97` 日常版。源码修改先做主机回归，待确认后合并构建。第 1 项是 macOS，第 2 项是关机。
2. 下一次部署后优先核对直触、UFS、自动登录、Wi-Fi、SSH 和短按免密唤醒。核对控制中心连续拖动和调回初始值，保留已有横屏及单指回退。
3. 在 ADSP 关闭时分开核对 PDC6 的两处配置、共享资源、USB 受电与升压状态、温区、引脚和总线。告警或归属未确认时不接管供电。
4. [联网电池实验](nx729j-build.md#两项菜单实测与无线回退)须另行确认。先核实共享供电、时钟、带宽、中断及回退路径，再考虑启动。电量、传感器、UCSI、音频各需独立的服务回执。
