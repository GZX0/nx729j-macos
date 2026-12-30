# NX729J · ADSP 看门狗 PDC6 读回

## 当前结论

手机运行的 `9def95e` 多次手动查询 PDC6 都没留下有效缓存，曾返回 I/O 错误。更早的内核读到过 PDC 3.0、类型 4、使能 0，当时没有第二处寄存器的读数。现有证据还不能确定本次失败在哪一处。ADSP 继续关闭，电量、[UCSI](nx729j-typec.md) 和传感器服务仍待验证。

2026-12-30 复查时 `adsp=0`、`usb=0`、`wifi=5`。SSH 读取 `kern.nxbat_start` 和 `kern.nxbat_publish` 均为 0，`kern.nxucsi` 为 `offline gen=0 version=0000`。手动采集 ADSP 状态得到 `rsc=60 ipcc=60 wdog=60 conflict=0 unknown=0` 和 `drv2=-9 issues=5 irq=1/0 wait=1/0/7 commands=16`。这次没有看到线路冲突，仍需核对单独的 PDC6 读数。下述修改已通过主机测试，手机尚未运行新内核。

## 进入 PDC 检查前的时钟域误判

这台手机的 `kern.nxbat_plan` 为 `xo=3 lcx=7/7 lmx=4/4 applied=0 bcm=70070000`。旧代码把 LP0 和 ACV 的域号 10 和 12 当成超限，手动请求会在触及 PDC6 之前因资源无效而终止。对照 Linux 6.18.66 的 [icc-rpmh.h](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/icc-rpmh.h) 与 [bcm-voter.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/bcm-voter.c#L157-L193)，VCD 是 8 位分组标签，批次数组容量不限制标签的数值。

| 实机资源顺序 | LP0 | SH0 | MC0 | ACV | CE0 | SN3 | SN0 | SH1 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 峰值 Y | 16383 | 16383 | 16383 | 8 | 16383 | 16383 | 16383 | 1 |
| VCD | 10 | 1 | 0 | 12 | 6 | 3 | 3 | 1 |

[ADSP 资源检查](../package/AdspProbe.cpp)现在单独识别这组完整标签。八项必须通过地址唯一性、布局、掩码和比例检查。还需从同一份表成功编码 LPASS、SCM 和两者的组合，实机预览分别为 1、2、3 批。此时新版应报告 `bcm=00000000`。无线驱动沿用原解析规则。三种计划都保持 `baseline=unknown applied=0`，不能据此撤销其他设备的请求。

[资源测试](../tests/nx729j_adsp_inventory.cpp)逐一替换 8 项中每项的其他 255 个编号，另测 40 个异常字段和别名组合。[启动测试](../tests/nx729j_adsp_survey.cpp)使用实机域标签和模拟寄存器，在旧横屏、原生横屏和保留桌面功能的两项菜单下都能到达 PDC6。模拟类型 4 和使能 0 时，仍在接管无线资源前退出。

## PAS 启动后的就绪通知

主机先重现 SMP2P 通知早于 READY 更新、随后没有第二条通知的超时。新逻辑只在 PAS 已成功、收到过对应 SMP2P 中断且已协商和固定槽位后，在原有 5 秒期限内安排一次至多 5 毫秒的短等待。复核同一 SMEM 地址、头部、对端、槽位及两次一致的状态后，仍由原处理函数判断 READY 和 fatal。没有中断、槽位改变、通道暂停或看门狗故障时不会靠超时进入运行。交接时若出现中断冲突，进入 READY 和建立 GLINK 前均会复核。此时序尚未在手机观察到。

## 红魔 A17 与 Linux 对照

- 用 [IRQ 核对脚本](../scripts/nx729j-adsp-irqs.py) 检查新版 HyperOS 4 移植包的 `vendor_boot.img`。7 份基础设备树都将 ADSP 看门狗接到上升沿 PDC6。范围起点为 SPI 480，对应 SPI 486、GIC INTID 518。
- [设备树与模块核对](../scripts/nx729j-io-wiring.py)检查了 29 份覆盖树中的目标条目和基础树。PDC 两段资源为 `0x0b220000 + 0x30000` 和 `0x174000f0 + 0x64`。未见目标覆盖树改变该路径，基础树没有 `qcom,scm-spi-cfg`。脚本没有实际应用覆盖树。
- 在内存中核对 [A17 模块指纹](../scripts/nx729j_ramdisk.py) 后检查 `qcom-pdc.ko`。模块的 `qcom_pdc_init` 取资源序号 1，无上述属性时使用 MMIO。`qcom_pdc_gic_set_type` 将父级 INTID 减 32 后按 32 个 SPI 为一组。SPI 486 的字节偏移为 `0x3c`，实际位置是 `0x1740012c` 的第 6 位。上升沿要求该位为 0。
- [Linux 6.18.66 qcom-pdc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/irqchip/qcom-pdc.c) 可核对主窗的版本偏移 `0x1000`、引脚配置偏移 `0x128` 和旧版使能字偏移 `0x10`。3.2 起使能改看引脚配置位 3。第二处的具体处理依据上述 A17 模块。

## 下一次合并内核后的判断

在桌面、触控供电就绪、DSP 关闭时，可按已有 SSH 流程显式请求一次 `kern.nxprobe=7`，读取同一轮 `kern.nxpdc6`。读取缓存本身不会触发硬件访问。下表均为预期分支，尚无本版真机结果。

| 结果 | 可确定的范围 |
| --- | --- |
| `error=pdc_map` | 主窗未能建立完整映射。 |
| `error=version_ones` | 版本连续两次全 1。停止后续访问。 |
| `error=config_ones`、`error=bank_ones` | 主窗引脚配置或旧版共享使能字稳定返回全 1。 |
| `error=reserved` | 主窗类型位为保留编码 1、3 或 5。 |
| `spi_level=na spi_error=map` | 主窗和中断前后稳定，第二处映射未建立。 |
| `spi_level=na spi_error=ones` | 主窗和中断前后稳定，第二处连续两次全 1，不能推定触发方式。 |
| `spi_level=0` 或 `1` | 正常格式不变。0 表示边沿位读为 0，仍需排除受限访问读零。1 表示电平模式。 |

[手动查询](../package/NxAdspAudit.inc) 仅在三条 IRQ 的标志和路由前后一致时发布记录。看门狗被占用、读取变化、休眠或供电失效时返回忙，丢弃旧记录。第二处异常时不发布 `v30_reset`。所有记录均为 `applied=0`。

[启动检查](../package/AdspProbe.cpp) 独立重新读取，拒绝所有部分结果。即使第二处能确认边沿，旧读数的类型 4、使能 0 仍不能启动。共享资源归属和中断交接还需分别核对。

## PDC 3.0 接管条件

对旧读数，手动检查可以继续读取 SPI 字。启动路径在类型 4 或未使能时就会拒绝，不需要读取 SPI 字。只有配置字恰为 6 且使能位为 1 才在启动检查中核对 SPI，映射失败、前后变化、全 1 或电平模式都无法通过。手动结果中的 `v30_reset=1` 只描述主窗的候选状态，不能证明已经取得配置权限。

核对 A17 模块时，`qcom_pdc_gic_enable` 在自旋锁下读改写偏移 `0x10` 的共享使能字，然后使能父中断。类型变更还涉及第二处共享字和父级待处理中断。Linux 的 PDC 驱动持有自己的锁，切换触发方式时可能清除其产生的边沿。现有 [ArmCpu 接口](../patches/nx729j-armcpu.patch) 仅管理 GIC 线路，[红魔按键路径](../package/ButtonProbe.cpp) 已排除旧平板的 PDC1 写入。这些条件无法证明拥有整个共享字，也无法证明待处理边沿可以安全清除。没有发现读不到第二处时可用的同机替代路径。

[PDC3 交接模型](../package/NxPdc3.h) 仅由[主机测试](../tests/nx729j_adsp_watchdog.cpp)实例化。修正了 SPI 读取期间权限失效、DSP 恢复运行或父中断撤销屏蔽后仍可能继续访问的问题。现在每次读取前后都检查，单次接管或释放期间还要求完整 SPI 字稳定。两次独立操作之间允许其他引脚变化。故障注入已重现旧逻辑失效，修正后看门狗、映射、观察及电源四项回归通过。模型未接入真机，没有新增硬件访问。

主机还复现了一处版本判断遗漏。原先 `0x30001` 至 `0x300ff` 通过版本检查后会跳过只针对 `0x30000` 的 SPI 核对。现已逐个测试这 255 个修订号，未经核实的 3.0 修订仍可读主窗，启动时返回不支持。此项不解释手机之前的 I/O 错误。新版实测时应先对比 `kern.nxcache` 的序号和第 7 项记录时间，避免把过期记录当成新结果。

## DRV2 等待掩码与 ADSP 事务

单独的 `drv2=-9` 表示至少一个等待掩码非零。若同时读到 `issues=5 wait=1/0/7` 和 `irq=1/0` 或 `3/0`，说明 TCS0 和 TCS2 留有等待掩码，TCS1 的等待掩码为零。Wi-Fi 在槽 0 发一条请求，触控在槽 2 发三条请求。[请求构造及结束代码](../package/QcomRpmh.c) 可以解释保留值 1 和 7。[无线交接](../package/WifiProbe.cpp) 还核对控制、使能、中断、设备状态与锁。不能从 −9 单独判定失败或允许交接，也不应清除相邻槽位。

同机 Linux 的 `sm8550.dtsi` 和红魔 A17 都选 DRV2、TCS 偏移 `0xd00`、SPI 5，活动槽排在最前，共三组。A17 的 7 份基础树在 `drv@2/channel@0` 都给出 `qcom,tcs-config = <2 3 0 2 1 2 3 0 4 1>`。[ADSP 设备树检查](../scripts/nx729j-adsp-irqs.py) 现已核对这项分配，避免只检查容量就认定槽位次序。Linux 的 [rpmh-rsc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c) 以锁和使用位图管理活动槽，按先撤销触发、再清除活动模式的顺序收尾。

修正了 [ADSP 请求](../package/AdspProbe.cpp) 的一个独立问题。旧逻辑双读了三组槽，却只把相邻两组的内容和中断纳入阶段检查。若 TCS1 在单次检查后变化，双读得到相同的异常值也可能继续。现在用已有的七次双读核对 TCS1 的等待、控制、状态及命令使能。写入之前必须空闲，触发前和完成后必须保留两条命令，确认中断前必须已撤销请求。没有新增读取或写入，不能替代资源独占交接。

## 主机回归

使用本地 A17 的 `modem.img` 和独立 Zig 缓存，15 项 ADSP 测试、18 项接线测试均通过。接线测试的 USB3 项在指定已核对指纹的 `QcomQmpUsb3.h` 后单独补跑通过。两份 ROM 核对脚本也已通过。

[电源事务测试](../tests/nx729j_adsp_power.cpp) 先重现旧逻辑遗漏，再对四个 TCS1 字段分别在七次检查的第一遍和第二遍注入变化。56 种情形都要求检查失败后不再写入，包括不得确认归属不明的中断。

[模拟映射](../tests/nx729j_adsp_pdc_map.cpp) 在 4 KiB 和 16 KiB 页上使用生产代码校验非对齐资源的页内偏移、短映射拒绝与释放。[观测和启动测试](../tests/nx729j_adsp_survey.cpp) 覆盖两窗故障、主窗复核、IRQ 变化、无效编码、输出截断和启动拒绝。对 v3.0 正常读数与 SPI 全 1 两种情形，分别在每个 IRQ 或 MMIO 读取点注入休眠以及触控供电丢失。
