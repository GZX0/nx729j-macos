# 红魔 8 Pro 串行总线检查

当前手机运行的 `fbbecf0` 尚无本页接口。ARM64 目标文件编译、主机模型、中断注册互斥和命令行测试已通过。蓝牙扫描与配对、肩键按压和马达振动均待真机验证。

## 为什么旧版看不到设备

原蓝牙检查要求 `adsp=0`。开机自动显示电量的配置使用 `adsp=2 nx-co=1`，会在读取固件之前退出。新版在 ADSP 进入稳定的 GLINK 阶段后，允许管理员再次通过原命令检查 46 份文件。文件读操作不占用 ADSP 交接锁，板级状态在启动前、文件读取之间和结果发布前复核。失去连接会撤回硬件观测。没有启用旧平板的蓝牙 DMA 和供电逻辑。

## 独立的时钟和中断检查

| 命令参数 | 固定范围 | GIC INTID | 本轮用途 |
| --- | --- | --- | --- |
| uart | QUP2 SE6，0x898000 | 493 | 核对 UART 固件、FIFO、DMA、分支状态 |
| left | QUP2 SE0，0x880000 | 405 | 核对左肩键的 SE8 当前协议，排除 SPI 和 I3C |
| right | I²C Hub 3，0x98c000 | 499 | 核对右肩键总线 |
| hub4 | I²C Hub 4，0x990000 | 500 | 核对右马达及功放共用的总线 |
| hub5 | I²C Hub 5，0x994000 | 501 | 核对左马达总线 |
| loopback | QUP2 SE6 内部 | 493 | 只在 uart 成功后，回读 8 个固定字节 |

硬件映射对照 Linux v6.18.66 的 [sm8550.dtsi](https://github.com/gregkh/linux/blob/v6.18.66/arch/arm64/boot/dts/qcom/sm8550.dtsi#L875-L1381)、[GCC](https://github.com/gregkh/linux/blob/v6.18.66/drivers/clk/qcom/gcc-sm8550.c#L1965-L2574) 和 [串口寄存器](https://github.com/gregkh/linux/blob/v6.18.66/drivers/tty/serial/qcom_geni_serial.c#L30-L91)。配件位置另见 [游戏按键](nx729j-game.md) 和 [蓝牙](nx729j-bt-next.md)。

- [ArmCpu 补丁](../patches/nx729j-armcpu.patch)只在注册锁内保留一个软件名额。检查未注册、未启用、未挂起、未活动、Group 1、电平中断和启动核路由。保留期间拒绝普通挂接和共享。没有对 GIC 写操作。旧令牌不能释放后来申请的总线。
- [时钟管理](../package/NxQupClock.h)要求所选分支原先关闭。先补齐缺失的共用时钟，再开启选定的分支，按相反顺序归还。原有投票和其他客户端位保持。时钟源、PLL、复位、引脚复用和供电保持原样。报告中的 Hz 是配置推算值。
- [控制器检查](../package/NxQupCheck.h)在时钟正常后两次读取协议、队列、DMA 和中断。所有 I²C 选项的串行引擎窗口都只读。未读写任何 I²C 从设备。UART 内部回环要求 GPIO76–79 仍为普通输入、GPIO81 下拉且低电平。回环后逐字恢复本次改变的串口配置。GPIO80 和 GPIO82 不参与。
- [运行入口](../package/NxQupStart.cpp)在独立线程中复核温度和启动状态。新内核首次实测仍有总线错误或卡死风险。遇到不能确认停机的情况，保留已申请的时钟和独占权并阻止下一次启动。不要在同次开机清理或覆盖未知所有者的寄存器。

## 下次在线验证

在加载新版并确认电量、SSH 和 ADSP 正常后，由管理员逐项执行。无需接 USB 配件。一次只执行一项，先阅读结果。

1. 通过 `sh nx729j-hardware.sh bt` 核对固件和只读寄存器。版本核验必须返回 46 个文件、零错误、稳定的引脚和 IRQ 493 为 60。
2. 用 `sh nx729j-qup.sh uart` 查看协议。成功后可单独使用 `sh nx729j-qup.sh loopback`。回环只涉及片内路径，仍需验证 WCN7850 的 H4 版本回应。
3. 通过同一工具的 `left`、`right`、`hub4`、`hub5` 逐项检查。后续还须分别核实 L9B、复位、从设备地址和总线复用。
4. `sh nx729j-qup.sh status` 只读缓存。成功要求 `qup=done step=11 err=0 retained=0`，回环还要求 `echo=8`。出现 `retained=1` 应停止该组验证，保留记录。工具不自动重试或重启。

**I²C Master Hub 特例。** [Linux 的 Hub 描述](https://github.com/gregkh/linux/blob/v6.18.66/drivers/i2c/busses/i2c-qcom-geni.c#L906-L948)明确禁用 DMA 并对缺少 HW_PARAM_0 的控制器使用[固定 16 个发送字](https://github.com/gregkh/linux/blob/v6.18.66/drivers/i2c/busses/i2c-qcom-geni.c#L1089-L1099)。Hub 3、4、5 的映射现在止于 0xe1f，不读取 IF_DISABLE 和 FIFO 容量寄存器。报告中的 `tx=16 rx=0` 表示固定发送深度、未查询接收深度。每次读取最多占一个接收字。SE8、UART14 仍要求真实的收发深度、字宽与 FIFO 可用。保留全部控制器的协议、DMA 选择、IRQ 和队列空闲检查。

模拟覆盖五路设备和 UART 回环的 1425 个存活检查、355 次引擎读、62 次写的逐点失败，另测 76 次映射故障、不同 CLK_OFF 与 HWCG 组合、中断冲突和短读。运行 `python -m unittest tests.test_nx729j_qup tests.test_nx729j_armcpu_irq tests.test_nx729j_bt_session tests.test_nx729j_controls` 可复核。
