# NX729J 一线通显示器的 AUX 开关

`fbbecf0` 直连带电显示器时，GPIO11 跟随 CC1、CC2、CC1，GPIO90 和 91 始终为输入。旧版只读取开关的输出锁存，导致两脚均显示 `na`。本次给现有只读查询补上输入电平。当前未读取外屏 EDID，未进行训练或出图。

## 依据

- 核对 [NX729J Linux DTS](https://github.com/KFCheems/nx729j-mainline-linux/blob/main/kernel/dts/sm8550-nubia-nx729j.dts) 的 GPIO11、PMIC GLINK 与 USB/DP 共用 QMP。SM8550 的 [TLMM 位定义](https://github.com/gregkh/linux/blob/v6.18.66/drivers/pinctrl/qcom/pinctrl-sm8550.c#L34-L47) 区分输入位 0、锁存位 1 和方向位 9。Linux [输出初始化](https://github.com/gregkh/linux/blob/v6.18.66/drivers/pinctrl/qcom/pinctrl-msm.c#L561-L585) 先准备锁存再开启输出。
- 用 [布线校验工具](../scripts/nx729j-io-wiring.py) 复查本地 HyperOS 4。七份基础设备树和 DTBO 第 14 项均通过校验。片段 61 指定 GPIO90 为低电平使能，GPIO91 为方向。DP 走端口 0。USB 3 的 165 组 QMP 地址与值和已校验的表一致，顺序不同。设备树声明 SuperSpeedPlus，实际协商速率未知。

## 下一次真机验证

新内核下运行 `sudo sysctl -w kern.nxprobe=12`，随后读取 `sysctl -n kern.nxdpsw`。每次换向后重新触发采样。仅在 GPIO11、90、91 的配置字均为 1 时，[查询](../package/NxDpSwitch.h) 才补充 `pad90` 和 `pad91`。检查这两个值是否稳定、是否随 GPIO11 反转。正反两次读值不一致时返回 `st=changed`，本次读数作废。

输入电平受上下拉及外部器件影响，无法证明开关接通。此时仍报告 `en_latch=na mode_latch=na aux_latch=unknown applied=0`。[SSH 输出解析](../scripts/nx729j-live.py) 同时兼容原格式和新增的两个字段。

[开关初始化](../package/NxDpRoute.h) 增加独立的准备阶段。要求板级管理者已独占这两脚、授权方向切换、确认供电稳定且 DP/AUX 空闲。另需当前插入的有效路由、HPD 高、GPIO11 方向一致、GPIO90 输入为高。先保持使能端隔离，再按原电平准备方向脚。任一步回读不一致就停止。手机尚无此权限提供者，现场查询不能触发任何写入。

本地 8 项测试通过，覆盖 64 种输入与锁存组合、配置变化、读取故障、授权丢失、写入丢弃、正反插、QMP、显示选模与训练模拟及 SSH 输出校验。Pin C 占用四条高速通道，验证 USB 3 需另选纯 USB 或支持两条 DP 通道的接法。

## 已接入的 DPTX0 识别流程

新增 [AUX 传输](../package/NxDpAux.h)、[板级控制](../package/NxDpProbe.h) 和 [主机工作线程](../package/NxHostStart.cpp) 的独立入口，供后续内核验证。上述早期版本缺少的控制权检查已在代码中补上，是否具备硬件条件仍需实测。手机上的 `fbbecf0` 没有这些入口。

先用同版 `nx729j-host.sh` 和 `nx729j-display-hid.sh` 放在同一受保护的目录。仅在已接带电一线通显示器、手机亮屏且出现新的 Pin C 高 HPD 时，从手机本地或 SSH 以 root 单独调用。

| 命令 | 作用 | 结果含义 |
| --- | --- | --- |
| `sh nx729j-display-hid.sh check-aux` | 只检查输入、6 路电源、GPIO、时钟和交接状态 | `aux=checked` 且 `writes=0`，没有读外屏 |
| `sh nx729j-display-hid.sh probe-aux` | 自带前置检查，重新采另一组电源和端口数据，最多执行一次接收端识别 | `aux=read`、`restored=1`、`edid>0` 才表示读到一致结果 |
| `sysctl -n kern.nxaux` | 只读上次记录 | `blocked` 查看 step、stage、rail、page、reg，`retained` 表示未证实完整还原，当前开机不再尝试共享控制器 |

两轮 UCSI 代次和 USBIN 编号必须分别连续，间隔小于 4 秒。两次充电输入均须为 4.75 至 5.25 V。HPD、方向、电源合同、变化序号、引脚初值、显示硬件版本、AUX 时钟及复位状态必须一致。使用独占 USB 主机队列，禁止访问 xHC、USB DMA 或电源投票。禁止修改 USB 主机模式、GDSC、DSI、链路和像素时钟、PLL 复位、TX 驱动、HDCP。内屏仍走原来的路径。

[Linux 6.18.66 时钟定义](https://github.com/gregkh/linux/blob/v6.18.66/drivers/clk/qcom/dispcc-sm8550.c) 证实两路像素时钟分别为 0x8050 和 0x8054，外屏 6 个分支都要核对。只接受两类组合 PHY 交接条件。USB 控制器已被置于复位时，PIPE 必须已关，不读 DWC3。PIPE 正在运行时，原设备端必须已停止，且已继承方向一致的独占 DP 线路。两种情况都要求 USB 高速 PCS 处于复位且未启动。不会为了通过检查主动复位正在工作的 USB。L3F 要求厂商 DP 目标 912 mV。现有固件能否留下这些状态尚未确认。

[SM8550 专用 PHY 初始化](https://github.com/gregkh/linux/blob/v6.18.66/drivers/phy/qualcomm/phy-qcom-qmp-combo.c)的 AUX 10 项与本机 14 号覆盖层相符。[AUX 控制器](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/msm/dp/dp_aux.c)在 0x0ae90200 的窗口中清除本次中断。读 DPCD、扩展能力、转接器信息与 EDID，最多 4 块，前后核对。仅向 E-DDC 写入地址选择，不写对端 DPCD。拒绝 NACK、错误字节数、意外 FIFO 序号、失联与校验失败。报告只给链路上限、选模和状态，不输出显示器序列号。结束时先隔离开关，再检查并反向恢复已改动的本机寄存器。若失去本机控制权，不回写旧值。

模拟覆盖正反插、冷态与既有 DP 状态、输入与输出引脚、AUX 时钟继承与暂时启用、拔线、低压、合同变化和新事件。完整回放 66 个事务读到 256 字节 EDID，得出 1920×1080 60 Hz。测试逐个丢弃写入或撤销所有权，并核对不会报告成功。还未验证真机 EDID、链路训练、桌面显示和 HDMI 转接器实际输出。
