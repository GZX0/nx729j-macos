# 红魔 8 Pro 的显示与 USB 适配参考

## 优先处理的故障

[真机记录](black-screen-live-2027-01-02.md) 已确认 GPU 反复报错，错误镜像中的固件和容器都与稳定版不同。仅修改旧清单后仍然黑屏。稳定回退使用已验证的 d0eb069 原件，SHA-256 为 09d60737264aa59a45e561bb90b8fb4acb0f0a04b9f412eb88aaf9f9157bc382。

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

## 70e0d69 的处理

1. 保留日常 macOS 启动参数 usb=0。仅在桌面稳定且电池、GLINK 和 UCSI 就绪后进行 USB 测试。
2. macOS 统一使用 NxHostStart 和 NxNativeController。原先的额外入口从平板 GPIO 和常量构造 CC 证据，也没有验证当前 NX729J 的 DMA 所有权。现将 nxusb_start 作为 nxnative_start 的同一处理函数入口，必须传经过审计和授权的连接代次。写入 1 将被拒绝。读取主机、输入和端口缓存可以使用 nxhost、nxinput 和 nxucsi。
3. 恢复桌面供电检查及 nxhost_rails 回读。只有特定 S6G 档位且双轮检查一致才接受相邻档，未调整电压或 USBIN 限制。保留原先启动期的 QUP 和共享供电行为。
4. 四条 DP 通道的显示器可先检查独立 D+/D−。只有新鲜的模式分配可以授权高速线。USB 3 需要专用 SuperSpeed 通道或可用的两通道 DP 分配。不得据旧 HPD 或 USB 能力位切换复用器。
5. 外屏先检查当前方向和 HPD，再核实 AUX、DPCD、链路训练和实际画面。显示器内置 Hub 需分别验证供电、真实系统设备树、输入报告和拔线回收。观察到 PD 或 HPD 不能代替这些结果。

## 后续源码中的主机就绪检查

这部分在 70e0d69 构建完成后修改。现有镜像中不含这项改动。真机上一轮停在 USBIN 与供电轨检查，还未到达控制器就绪检查。

[Celebrative/NX729J 的 8e704f0](https://github.com/Celebrative/NX729J/tree/8e704f0bbdd6fc0a205db150528c7271f668ee86) 和本项目的 `package/UsbProbe.cpp` 内容相同。它固定的 [UniXNU/QcomDwc3](https://github.com/UniXNU/QcomDwc3/blob/7a21e1b48442ff8db3d055eef04764955649837f/QcomDwc3.cpp) 相比本项目的 7c13943 多 9 个提交，含合并提交。参考实现的 `waitXhciCnrClear` 在切到主机后先等 20 ms，再每 5 ms 读取一次 USBSTS，最多 200 次。

- 在 [NxHostPhy](../package/NxHostPhy.h) 中，旧逻辑先查 USBCMD，再要求状态已为 HCHalted。CNR 仍为 1 时可能过早退出。新版待 20 ms，再确认连接和时钟。首次接手在 200 ms 内最多读 20 次 USBSTS，每轮间隔 10 ms，沿用原先的 1 秒交接和 1.8 秒启动限制。只在 CNR 清除并确认 HCHalted 后读取 USBCMD，要求其为零。再次核对状态、连接与能力寄存器。复查过程中 CNR 再次置位会停止交接。
- 出现供电、接线、时钟、控制器错误，或者发生保存和恢复操作时立即停止。未添加硬件写入，未改变 PD、电压范围、USB3 复用、DMA 或系统电源策略。保留 macOS 独立的 IOUSBHostFamily 路径。参考驱动给 AppleUSBXHCI 的补偿定时器和强制端口电源操作没有移植。
- [寄存器模拟](../tests/nx729j_host_phy.cpp) 覆盖延迟就绪、CNR 期间 HCHalted 两种状态、过期、二次置位、命令非零、能力偏移变化、错误位和撤销。主机、PHY、板级和 DWC3 的 14 项测试通过，含 Hub、DP、双向插头、拔线及冷启动失败模拟。还需要真机验证。
