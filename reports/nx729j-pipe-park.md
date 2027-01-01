# NX729J 从 USB3 交接到 DP 和独立 USB 2.0

早期 [NX729J 启动记录](nx729j-build.md) 显示 QSCRATCH 三个相关字为 `4/10000000/0`，两个供电域和 PIPE 均在运行。DWC_usb31 处于停机状态，事件计数为 0。这组记录来自旧版启动流程，不能代替本次新采样。仅支持独立 UTMI 的[外屏和键鼠入口](nx729j-dock-desktop.md)要求 QSCRATCH 为 13、PIPE 已关闭。两者之间原先缺少交接步骤。

## 条件及顺序

1. 只接受已获得有效 Pin C 或 Pin D、高 HPD、无 IRQ 的带电显示器。手机是 USB 数据主机、受电端，合同含 USB 通信能力。每轮实测 USBIN 4.75 至 5.25 V。实机过去读到的 4.652 V 和 4.734 V 不能用于此操作。电池组电压和合同请求均不可替代 USBIN。
2. 两个不同且相邻的 UCSI 和 USBIN 代号必须属于同一连接，方向和变更计数一致。复核 CC、GPIO11、中继器、供电、温度、DWC3 停机状态、QMP 仅分配给 USB、参考时钟、显示硬件空闲。对照 15 项固定值和 6 个控制字。USB3 已在传输、有其他 DP 使用者、时钟门状态不明确或显示器已更换时停止。
3. [NxPipePark.h](../package/NxPipePark.h) 对 QSCRATCH 为 4 的状态执行 4 → 0x104 → 0x10d → 13，两次间隔均至少 5 微秒。时钟切换期间不访问 DWC。原来已经是 13 则跳过。只有在已知中间值且仍具备本地控制权时，失败路径才允许清除 CLK_DIS。保留失败状态。
4. 使用公共 GCC 更新函数关闭 USB PIPE 分支，等待读回关断。依次置 USB PCS 复位、停止 PCS 和 PLL、关闭 PCS 本地电源、保持两个客户复位、保持 COM 复位、清除 USB 模式。所有写入都有地址、旧值、新值方向限制，保留无关位。复核停机、时钟和接线后才返回 `isolated`。有过写入的异常将封存状态，禁止重试和接管。
5. 此动作没有 xHC、DMA、USB2 PHY、PMIC 写通道或 DPTX 写权限。不修改充电、外部供电、GPIO、方向、外接开关和充电器合同。停机后的 USB 设备控制器保留在 UTMI 时钟上。后续启动必须重新检查全部资源和供电。

参考同机设备树、[SM8550 QMP combo 驱动](https://github.com/gregkh/linux/blob/v6.18.66/drivers/phy/qualcomm/phy-qcom-qmp-combo.c#L3639-L3693) 和 Android SM8550 的 `dwc3_msm_switch_utmi`。电源、固件状态及打开时序仍需实机对照。

## 手动调试入口

仅在装有新内核时，由管理员在同版脚本目录执行。Pin D 在参数末尾加 `-pin-d`。没有启动项、热插拔自动执行或失败重放。

| 命令 | 观察点 |
| --- | --- |
| `sh nx729j-display-hid.sh check-pipe` | 只检查。成功应有 `pipe=checked stage=5 writes=0`。若已独立隔离，直接用独立的 `check-dock` 检查 |
| `sh nx729j-display-hid.sh park-pipe` | 重新完成检查，再取得第二组供电和端口证据。只接受 `pipe=isolated stage=10 recovery=0 retained=0`，原始时钟 0 应有 10 次写入，7 应有 7 次 |
| `sysctl -n kern.nxdp_pipe kern.nxhost_audit kern.nxhost` | 只读缓存。遇到 `blocked` 看首个异常地址和检查阶段，`retained` 时保持停用 |
| `sh nx729j-display-hid.sh check-dock` | 重新检查双通道工作条件。前面的隔离不会启动桌面或授予输入权限 |

## 测试范围

本地主机模型已覆盖 8 种方向、初始时钟及客户复位组合，340 次写入中断、每次读失败注入、48 种不符合要求的硬件值和快照字段逐项变化。完整的内核工作线程新增 17 个场景，其中两条正常链路继续启动了模拟的外屏、USB2 Hub 和键鼠。故障场景包括接线和合同改变、忙设备、复位或低功耗、IRQ、抢占和门控失败。ARM64 目标文件核对两个入口的参数分别为 (1,0,15) 和 (1,0,32)。

尚未构建或在手机运行。原内核 `fbbecf0` 保持运行，未申请主机接管。
