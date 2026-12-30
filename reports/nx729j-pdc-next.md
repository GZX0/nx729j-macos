# NX729J · ADSP 看门狗 PDC6 读回

## 当前结论

已刷的 `9def95e` 两次手动查询 PDC6 都没留下缓存，复测返回 I/O 错误。更早的内核读到过 PDC 3.0、类型 4、使能 0，当时没有第二处寄存器的读数。现有证据还不能确定本次失败在哪一处。ADSP 继续关闭，电量和传感器服务仍待验证。

本次修改只区分读取失败的阶段。它没有新增寄存器地址、修改中断、投票供电或启动 DSP。主机测试使用模拟映射，手机尚未运行这份改动。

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

## DRV2 等待掩码与 ADSP 事务

单独的 `drv2=-9` 表示至少一个等待掩码非零。若同时读到 `issues=5 wait=1/0/7` 和 `irq=1/0` 或 `3/0`，说明 TCS0 和 TCS2 留有等待掩码，TCS1 的等待掩码为零。Wi-Fi 在槽 0 发一条请求，触控在槽 2 发三条请求。[请求构造及结束代码](../package/QcomRpmh.c) 可以解释保留值 1 和 7。[无线交接](../package/WifiProbe.cpp) 还核对控制、使能、中断、设备状态与锁。不能从 −9 单独判定失败或允许交接，也不应清除相邻槽位。

同机 Linux 的 `sm8550.dtsi` 和红魔 A17 都选 DRV2、TCS 偏移 `0xd00`、SPI 5，活动槽排在最前，共三组。A17 的 7 份基础树在 `drv@2/channel@0` 都给出 `qcom,tcs-config = <2 3 0 2 1 2 3 0 4 1>`。[ADSP 设备树检查](../scripts/nx729j-adsp-irqs.py) 现已核对这项分配，避免只检查容量就认定槽位次序。Linux 的 [rpmh-rsc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c) 以锁和使用位图管理活动槽，按先撤销触发、再清除活动模式的顺序收尾。

修正了 [ADSP 请求](../package/AdspProbe.cpp) 的一个独立问题。旧逻辑双读了三组槽，却只把相邻两组的内容和中断纳入阶段检查。若 TCS1 在单次检查后变化，双读得到相同的异常值也可能继续。现在用已有的七次双读核对 TCS1 的等待、控制、状态及命令使能。写入之前必须空闲，触发前和完成后必须保留两条命令，确认中断前必须已撤销请求。没有新增读取或写入，不能替代资源独占交接。

## 主机回归

使用本地 A17 的 `modem.img` 和独立 Zig 缓存，15 项 ADSP 测试、18 项接线测试均通过。接线测试的 USB3 项在指定已核对指纹的 `QcomQmpUsb3.h` 后单独补跑通过。两份 ROM 核对脚本也已通过。

[电源事务测试](../tests/nx729j_adsp_power.cpp) 先重现旧逻辑遗漏，再对四个 TCS1 字段分别在七次检查的第一遍和第二遍注入变化。56 种情形都要求检查失败后不再写入，包括不得确认归属不明的中断。

[模拟映射](../tests/nx729j_adsp_pdc_map.cpp) 在 4 KiB 和 16 KiB 页上使用生产代码校验非对齐资源的页内偏移、短映射拒绝与释放。[观测和启动测试](../tests/nx729j_adsp_survey.cpp) 覆盖两窗故障、主窗复核、IRQ 变化、无效编码、输出截断和启动拒绝。对 v3.0 正常读数与 SPI 全 1 两种情形，分别在每个 IRQ 或 MMIO 读取点注入休眠以及触控供电丢失。
