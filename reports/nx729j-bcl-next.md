# 红魔 8 电流监视器的型号核对

## 0c35cef 实机结果

2026-12-31，电脑直连，ADSP 接管前通过 SSH 请求一次采样。旧版 `9def95e` 只报告 SID 7 的外设型号不符，0c35cef 首次回读到稳定的 TYPE 和 SUBTYPE。

```text
BCL st=-5 page=747 reg=04 observed=0902 applied=0
```

这个结果只确认 PM8550B 的 0x747 页为 09/02。驱动没有读取监视器的启用状态、电压或电流，不能将其解释成电池没电、充电关闭或电流为零。充电控制器的独立读数见[本轮实测](nx729j-online-0c35cef.md)。

## 板级证据

- A17 DTBO 14 的两个 IBAT 热区均指向 PM8550B 所在的 SID 7、基址 `0x4700`。对应的 SPMI 外设页是 `0x747`，不能套用 SID 1 的地址。
- A17 原包的 `bcl_pmic5.ko` 已用仓库的固件校验脚本核对。其 `bcl_probe` 内直接调用 `regmap_read` 的位置依次为模块 `.text` 的 `0x458`、`0x474`、`0x4a0`、`0x4c4` 和 `0x534`，对应外设偏移 `01`、`00`、`0e`、`0f` 和 `72`，后面三项取决于版本。这里没有对 `04/05` 型号字节的直接校验。厂商探测代码还会写使能位，当前驱动不执行这一步。
- 旧候选 `0x0d12` 来自通用枚举 FG 与 FG_BCL。[同一份头文件](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/pmic_devices/common/src/hw_module_type.h#L441-L447)把 TYPE 9 列为 ALARM，未定义子型 2。[同平台的温度告警驱动](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/thermal/qcom/qcom-spmi-temp-alarm.c#L790-L796)只支持 08、09 和 c0，不能混用。
- 同平台 [bcl_version_init](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/thermal/qcom/bcl_pmic5.c#L1000-L1034)与 A17 的探测顺序吻合。先读主、次修订号，主版本 4 起再读两项硬件参数。厂商的使能写入独立于这些静态字段。

## 已刷入的型号诊断

[驱动](../package/NxBcl.h)仅在首次读取的外设身份不符时增加诊断。先核对 PM8550B 的 `0x5147`，再按 `04,05,05,04` 顺序读取外设型号，最后复核 PM8550B、两个 APID 的唯一性、映射、归属和观察通道可用性。只有两遍完全一致且两个字节均非 `00/ff` 时，原有 `st=-5` 行才增加 `observed=TTSS`，其中 `TT` 为 TYPE，`SS` 为 SUBTYPE。若首次 TYPE 已是 `00/ff`，立即退出。后续读数变化、超时、通道被占用或映射变化均不发布型号。

## 后续源码，仅核对版本

仅当 PM8550B 标识 51/47、SID 7、页 0x747、正反两次 TYPE/SUBTYPE 均为 09/02 时，允许读取 01 和 00。主版本至少为 4 时再读 0e 和 0f。反向复读各字段后再次验证 09/02、PM8550B、APID 映射和归属。遇到变化、全一、主版本为零、超时或并发占用，丢弃整组数据。其他未识别的外设仍止于型号。

返回值保留 `st=-5 observed=0902`，额外带 `rev` 和 `param`。低版本显示 `param=na`。此次扩展不会读取 46、72、76 或 86，不写 PMIC，不上报电量。分阶段版在 IPCC 接管前才允许手动触发。0c35cef 的实测没有这些新字段。

[主机模型](../tests/nx729j_bcl.cpp)保留旧候选 20 次访问和未知型号 8 次访问的路径。板级版本读取有 14 或 18 次访问。三类路径合计 46 个超时注入点，另外覆盖读拒绝、型号抖动、参数变化、错误 PMIC、重复映射、归属变化和读取终止。型号以外的板级字段均为模拟数据。
