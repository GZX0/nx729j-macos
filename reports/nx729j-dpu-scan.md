# NX729J 外屏内存扫描

手机仍在运行 `fbbecf0`，USB 口接一线通显示器。2027 年 1 月 1 日 08:02（本地时间）通过 SSH 回读到电量 100%，电池温度 32.6°C，变化确认 6/6，通知确认 10/10。最后一条通知已过期，主机写入计数为零，系统只列出一个显示器。没有通过旧内核操作新接口。

## 参考和修正

依据 Linux v6.18.66 的 SM8550 DPU 9.0 目录、CTL、SSPP、LM、PINGPONG、INTF 和显示格式实现，MDSS 基址是 `0x0ae00000`，目录内的偏移还要加 MDP 的 `0x1000`。此路径使用 CTL1、DMA4、LM4、PP4 和 INTF0，保留 DSI 控制器。不会设置全局中断、MDSS 电源、整机时钟、UBWC 或安全属性。

* `SSPP_SRC_CONSTANT_COLOR` 在 `0x3c`，`0x44` 属于 UBWC。常量颜色开关是 SRC_FORMAT 位 22。误写到 SRC_OP_MODE 位 22 会改动去隔行。
* `mdp_common.xml` 定义 BPC8 为 3，RGB888 的 INTF_PANEL_FORMAT 为 `0x213f`。不透明前景在 LM 使用前景常量 255、背景常量 0。
* 9.0 使用 CTL_FETCH_PIPE_ACTIVE 选择 DMA4 并在 LM4 的 EXT4 设置混合层。未访问只供 12 代及以后的 CTL_PIPE_ACTIVE 和 CTL_LAYER_ACTIVE。
* 另五个 CTL 都不得占用 DMA4、LM4、MERGE3D2、INTF0 或把 PP4 接到另一接口。要求持续存在内屏 DSI 的活动位。发生冲突时保留内屏设置。

## 独立阶段

只有明确的 `nxdp_scan_check` 与后续 `nxdp_scan` 同时通过，才允许让 DPU 读取专属线性 BGRA 网格。两个阶段要求相邻的新供电和连接器样本，且有效的 Pin C 或 D、HPD 高、PD 数据合同、接线方向和端口状态连续。AUX、图案发生器和 USB 路径的预检无法授权扫描。检查通过也不会自动开外屏。

通过受信任目录的同版 `nx729j-display-hid.sh` 执行 `check-scanout` 只核对资源。选择 `test-scanout` 会自行重做预检，然后申请一次约 1.2 秒的 DPU 扫描。Pin D 在命令后加 `-pin-d`。P0 内部图案发生器保持关闭。测试图没有读取手机桌面。四通道可选择 1080p 或 720p，两通道在 HBR 训练通过时也可选择 1080p。只选择两次 EDID 均公布的时序。RBR 每通道 1.62 Gb/s，HBR 每通道 2.70 Gb/s。

IOBufferMemoryDescriptor 完成 prepare 后，每个 4 KiB 页均与内核地址转换、普通缓存属性、16 KiB 物理页分组及重复页检查核对。只清理私有缓冲区的缓存，通过 NativeUfs 既有显示域槽 7 进行映射。1080p 需要 2028 个 4 KiB 页，720p 需要 900 个。没有额外 USB DMA、物理地址输入或用户可读的页表。

检查 `kern.nxaux` 返回 `aux=scanout`，`kern.nxdp_video` 返回 `chart=scanout`，`kern.nxdp_plane` 返回 `plane=scanned`、120 轮、48 至 110 个硬件帧、active=0、released=1、retained=0。先请求视频空闲，再停止 INTF0，撤销取图并确认 CTL 清空，最后解除槽映射、释放内存并停止像素时钟。超时、丢失本地所有权或 TLB 结果不明时保留可能仍被硬件访问的页面，拒绝第二次启动。

## 覆盖范围

本机测试包括正反插、两种通道分配、冷启动和继承时钟、寄存器占用、掉线、帧计数回绕、欠载、温度告警、资源交接变化、分散页、缓存维护和失败时保留供电路径。测试对 82 个写入点逐一注入丢写、丢回执和失去所有权，共 246 项。另在实际工作线程中检查了内存生命周期和两阶段授权，ARM64 目标编译验证了预检和扫描的入口编号 9 和 10。

本阶段只能验证外屏内存扫描路径。真实出图、长时间热插拔、桌面切换、Hub 键鼠与视频并行都要分别记录真机证据。
