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
