# 红魔 8 Pro 的 USB 3 主机交接

## 当前进度

新增一条由 SSH 单独启动的 SuperSpeed 主机路径，目标是读取带电空 Hub 的设备、配置和 BOS 描述符，随后释放设备槽并停机。此路径不会向 Hub 发送 SET_CONFIGURATION，不会上挂系统磁盘。速率字段表示 xHCI 根端口协商值，实际吞吐量仍需单独实测。当前 fbbecf0 尚未运行此项。

红魔同机 [Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L1170-L1178) 把组合 PHY 的两路电源接到 L3E、L3F。HyperOS 4 的七份基础树给出 1.2 V 和 0.880–0.912 V，DTBO 14 的第 13 个片段用 periph-5c3-supply 指向 L3F。Linux 6.18.66 的 qcom-rpmh-regulator.c 将 PM8550VE 的 LDO3 归为 NLDO515。[本机校验](../scripts/nx729j-io-wiring.py)同时检查了 USB3 表和 QMP 控制寄存器偏移。

## 测试条件

- 在手机上使用匹配版本的 [nx729j-pipe.sh](../scripts/nx729j-pipe.sh) 和 [nx729j-host.sh](../scripts/nx729j-host.sh)，放在同一个由 root 管理的目录。先确认电量服务正常、UCSI 已注册、PAN 在监听，手机亮屏。每次启动只用一个活动的主机测试。
- 只接有外部 5 V 供电、支持 USB 3 的空 Hub。显示器用的 Pin C 分配全部四条高速通道。Pin D 的共享模式也未在本次授权内。禁止沿用过期的显示通知。
- 管理员用 `sh nx729j-pipe.sh audit` 先看继承条件。检查通过会返回 `audit=pipe`、零控制器写入、零 DMA。如需一次完整测试，直接使用 `sh nx729j-pipe.sh probe`，它从头检查并要求第二次新测量。状态由 `sh nx729j-pipe.sh status` 只读回显。
- [电源检查](../package/NxHostRails.h)在原有五路基础上单独核对 L3F，双向 84 次 SPMI 读取。USB 2 仍是原有 70 次。没有调压。两轮测量要有相同的端口、合约、方向和通知计数，电池电量至少 20%，温度 5–42°C，实测输入 4.75–5.25 V。没有显示通知的纯 USB 接法不会制造 PAN。
- [组合 PHY](../package/NxPipe.h) 只读映射，要求 GCC、TCSR、USB 和 PHY 电源域均已就绪，COM 为 USB-only，方向与 CC 和 GPIO11 相符，PCS 已启动，PIPE 已运行。初始 DWC3 须处于设备模式且已停机。保留 PIPE，不修改 QMP、VBUS 和高速复用。D+/D− 使用红魔专用的 eUSB2 初始化。遇到改向、掉电、链路失锁即停止，不切去另一种模式。
- [工作线程](../package/NxHostStart.cpp) 使用相同的受限 SID 与 DMA 窗口，读取 USB3 Supported Protocol、PSI 和 PORTSC，要求已在 U0，且协商结果不高于 DWC3 报告的物理速率。完成地址分配、设备和配置描述符校验、Disable Slot 后，返回 `host=hub`、`result=15`、`completions=9`、`halted=1` 以及 `mbps=5000` 或 `mbps=10000`。端口不会收到 USB2 reset 或 SuperSpeed warm reset。

## 验证边界

本机模拟实际线程入口，5 和 10 Gb/s、反插、错误描述符、相邻代次不一致、训练过程中失锁、错误端口速率、超过物理上限和 21 项时钟及 PHY 反例均有覆盖。BOS 的头和正文分别读取，必须与实测速率相符，10 Gb/s 需要 SuperSpeedPlus 的对称单通道子链路证据。测试还覆盖前后长度或能力数不一致、只有 5 Gb/s 能力、短应答和读取时换线。解析完成后清除暂存数据，不上报容器标识。另测 L3F 不存在、类型不符、越界和任一读失败。实机可能没有继承已运行的 PIPE。该情况下需看失败的寄存器和供电页，再决定是否具备冷启动条件。不会使用平板 PS5169 或直接写入其他设备的初始化值。

## 同坞输入

带电纯 USB 坞接上键盘或鼠标后，用单独的 `sh nx729j-pipe.sh hid` 入口做一次短测。不要连接显示器、磁盘或其他外设。普通 probe 仍然不发 SET_CONFIGURATION。此项也不会开启尚未供电的插口。

- 仅复用同次接入、同一控制器和已在运行的 PIPE。USB 3 端校验 BOS 后关闭设备槽。保留命令、事件和 EP0 游标，清理已关闭设备的上下文。若完成回执不符，不能继续。
- 仅重置 USB 2 根端口，单独发现支持 TT 的自供电 HS Hub。沿用 500 mA 设备预算和专用键鼠传输，主动阶段最多 1 秒。高速端必须保持同速、连接、U0 且无新变化或故障。键鼠仍经 480 Mb/s Hub 连接。
- 成功记录含 step=paired、mbps=480、ss_mbps=5000 或 10000、inputs 大于零、halted=1、unresolved=0。报告计数为零仅说明未收到输入动作。没有读取设备序列号。`hid` 保持短测。需要持续输入时使用下述独立命令。
- 显式执行 `sh nx729j-pipe.sh keep-hid` 时，脚本需要同目录的 nx729j-hid-watch.inc。仅适用于纯 USB 坞。允许无通知或明确的 USB 模式通知，后者要求方向一致且已收到确认。两个端口都通过枚举后才能续期。持续校验六路电源、USB 合同、端口方向、原速率和 PIPE。两次完整复查后脚本才回报持续输入。使用 `sysctl -w kern.nxhid_keep=0` 请求结束，核对 nxhost 及 nxhid_watch 的退出记录。仍禁止给下游插口上电。
- 两种接入都要求 PD 请求中 USB 通信能力有效。明确的 USB 通知有效期内才能启动。已运行的伴随键鼠完成独立续期后可以跨过通知的 30 秒期限。新通知即使内容相同也会撤销续期，不能沿用过期通知启动另一项测试。此处不接受 Pin C 或 Pin D 分配。
- 两个方向的 USB 通知都通过了 128 轮 GLINK 续期。5 与 10 Gb/s 各模拟了 32.5 秒键鼠工作和退出，并覆盖链路中断及锁相丢失。未在 fbbecf0 上测试。
- 软件测试覆盖两种插头方向、两种高速档位、插拔、过流、缺失伴随端口、设备槽错误、旧命令或传输回执、失去独立供电、非 Hub、相邻代次变化及失锁。测试中收到按键和鼠标数据，退出时释放所有输入。仍需在手机验证实际协商与输入。
