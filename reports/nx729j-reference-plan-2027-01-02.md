# NX729J 后续适配方案

## 结论

当前最危险的问题不是 USB 线材，而是启动期把共享的 USB3/DP 资源和内屏显示路径放在同一份未完全隔离的内核里。稳定版 `d0eb069` 能正常点亮屏幕。问题版 `74ffd84` 的容器清单仍引用旧内核的代码长度和 HMAC 偏移，实际内核已经移动了 HMAC 区域。这个完整性错误足以造成启动后黑屏，不能用来判断显示驱动本身是否损坏。

已经生成并校验完整性修复镜像 `boot_a-74ffd84-integrity-fixed.img`。它只修正内核清单和哈希，不改变 Data、菜单或分区布局。下一次真机验证应先使用它做显示基线。若仍黑屏，立即回到 `nx729j-macos/boot_a-a83e4c3-stable-data.img`，停止继续叠加 USB 代码。

## 参考项目的取舍

### Celebrative/NX729J 红魔 8

可用作硬件参数参考的部分

- `ShengDp.cpp`、`ShengDpu9Backend.cpp` 和 `ShengExternalDisplay.cpp` 的 DP/HPD/DPU 时序
- RM692H0 面板命令和早期 OLED 启动延迟
- 风扇的 PM8550 LPG、GPIO9、LDOB16 和转速输入
- WCD938x、SoundWire 和竞技键相关的板级资源
- NX729J 的 DTS 地址、保留内存和中断编号

不能直接复制的部分

- `UsbProbe.cpp` 的延迟启动模型不包含本项目需要的 UCSI freshness、USB/DP lane 交接和失败回收
- board.toml、DTS、分区布局和启动菜单不能替换当前 macOS 27.3 配置
- iOS 27.0.1 的 sm8550 提交与当前 macOS 27.3 的提交不同

### OnePlusPad / SM8750 UniXNU

USB/DP 控制架构应按它拆分

1. UCSI 发布 `version/owned/ready/valid/generation/updated_ms/expires_ms`，过期 observation 只能拒绝 host，不能继续使用上一次的状态。
2. 一个 USB-C owner 负责读取 UCSI、方向、VBUS 和 DP lane，再串行切换 USBSS、QMP、retimer 和 DWC3。
3. host session 采用 `hostStart -> liveUp -> appleUpTraced -> liveDown -> giveBack`，失败后把控制器归还 device role，禁止在同一连接上重复写 PHY。
4. DP client 与 USB host 分离。显示器换线时先停止 host session，再重新选择 lane 和 HPD。
5. USBSS 的 D+/D-、AUX、SBU 和方向切换通过一个锁串行化，不能由 DWC3 和 DP 各自直接写 PS5169/QMP。

## 当前 NX729J 需要改的地方

- 保持日常 macOS 菜单 `usb=0`，避免 UFS/Wi-Fi 启动阶段访问 DWC3。
- 保留 `kern.nxusb_start=1` 的桌面后授权入口，USB 数据主机只从这个入口启动。
- 把现有 `QcomDwc3` 中的 `retimerInit`、QMP USB3 初始化、DP mode hook 和 host session 拆成同一个 USB-C owner 的阶段调用。
- 为 UCSI observation 增加明确的 `updated/expires/generation` 校验，端口变化时使旧 Grant 失效。
- 失败时同时清除 `gUsbGrant`、`gUsbStarted`、QMP/retimer mode 和 DWC3 lease，禁止重试同一代次。
- DP/HDMI 先完成 HPD 和 lane 事件记录，再做 link training。没有有效 HPD 不得写 DP lane。
- USB 2 Hub、USB 2 HID、USB 3 retimer、DP 输出分四个阶段验收。每阶段只允许一次硬件启动。

## 下一次只做一份镜像

源码合并内容应包括

- `31d57d6` 的 USB/显示共享资源失败回收
- UCSI observation freshness 和 generation gate
- USB-C owner/session 状态机
- USBSS 单锁
- 保持 `usb=0` 与两项菜单
- 修正封装脚本，强制从实际 Mach-O 重新计算 kernel hash、code bytes、HMAC offset 和 HMAC hash

构建前必须通过

- 全量本地测试
- boot 容器独立解包、manifest 与 Mach-O 五项元数据复核
- 菜单项只包含 macOS、Power off
- `usb=0` 确认在 macOS 项，而不是顶层 iPadOS profile

## 真机验证顺序

手机在手边后只刷一次 boot_a，顺序固定为

1. 不接 USB/Hub/显示器，确认屏幕、触控、Wi-Fi、SSH 和两项菜单。
2. 桌面后执行 `kern.nxusb_start=1`，只读 UCSI/CC/VBUS，不启动 xHCI。
3. 无源 USB 2 Hub 加单个键鼠。
4. 带 PD Hub 加键鼠。
5. USB 2 Hub 枚举。
6. USB 3 retimer 和 xHCI。
7. HDMI/DP HPD，再做 DP link training。
8. Hub、键鼠、DP 并行。

任一步出现黑屏、桌面卡死、USB 控制器无响应或端口代次不一致，立即停止当前 session，保存 SSH 日志，回收 lease，不重复刷同一连接。
