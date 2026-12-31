# 红魔 8 Pro 的 CPU 频率观测

手机已实测 8 核在线。当前 fbbecf0 未映射频率域，不能确认运行中频率或功耗。
本地新版支持在手机上按需读取硬件请求和反馈。未接管调频，未设置最高频率，
没有修改温度阈值、内存和 L3 投票，也不会在启动时采样。

## 核对依据

[红魔 Linux 的板级时钟](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L1180-L1182)
为 76.8 MHz。按 [SM8550 设备树](https://github.com/gregkh/linux/blob/v6.18.66/arch/arm64/boot/dts/qcom/sm8550.dtsi#L5261-L5276)
和 [EPSS 驱动](https://github.com/gregkh/linux/blob/v6.18.66/drivers/cpufreq/qcom-cpufreq-hw.c)
的频率换算，L 值采用 19.2 MHz，备用源采用 GPLL0 的一半即 300 MHz。
这两个系数沿用 SM8550 时钟树，未在本机实测频率。

[板级脚本](../scripts/nx729j-io-wiring.py)检查 HyperOS 4 的七份基础设备树和
第 14 号覆盖层，核对频率域、时钟引用和 CPU 的归属。只读窗口均短于设备树给出的 4 KiB。

| 域 | 逻辑核心 | EPSS 基址 | 最多读取的请求数 |
| --- | --- | --- | --- |
| d0 | 0–2 | 0x17d91000 | 3 |
| d1 | 3–6 | 0x17d92000 | 4 |
| d2 | 7 | 0x17d93000 | 1 |

## 新内核验证

管理员执行一次以下命令。不要改变 cpufreq=0 或 thermal=0 的启动参数。

```sh
sudo /usr/sbin/sysctl -w kern.nxepss_sample=1 && /usr/sbin/sysctl -n kern.nxepss
```

* `gen`、`age_ms` 指本次快照代次和从请求开始算起的年龄。只读查询不会重新采样。
* `cpu_dc` 是三个域的测点最高温，单位 0.1 °C。`alarm` 是三个 TSENS 控制器的上限、临界和最高温告警掩码。
* `levels` 和 `top_khz` 仅表示硬件表中的档数和表内最高频率，包含潜在单核档。两遍读取必须一致。
* `voters` 由 DCVS 控制位决定。`req_khz` 为稳定请求中的最小值和最大值。`moving` 表示采样间请求变化，舍弃该组请求。
* `lmh_khz` 是前后两次域状态反馈。任何频率字段为零均按无有效读数处理。单次反馈偏低不能证明发生热限频。尚需分别在空闲、轻载及持续负载下对比温度、电池电流和反馈变化。
* `off` 对应未使能的域。`na` 表示无法读取或一致性检查未通过。所有域都无效时整组作废。该接口不读取电压表，不写硬件，不会启动旧版平板策略。

本地模拟覆盖 40 行完整表、重复终止行、无效电平、读取中表项改变、请求变化、温度缺失、休眠和各次读取失败，另核对缓存权限、时间和错误处理。以上仍需更新内核后实测。
