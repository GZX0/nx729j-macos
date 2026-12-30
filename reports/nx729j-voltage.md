# NX729J 电压输入和电量来源

已在主机模型中支持 3 个原厂电压输入。尚未触发手机 ADC，现有状态快照也不包含新鲜的电压码。电池百分比和双串电池组电压仍需电量计的实时回执。

## 原厂电压通道

| A17 DTBO 14 节点 | 输入 | 能确认的含义 |
| --- | --- | --- |
| `pm8550_vph_pwr` | `18e` | PM8550 的 VPH 供电轨 |
| `pm8550b_vph_pwr` | `78e` | PM8550B 的 VPH 供电轨 |
| `pm8550b_vbat_sns_qbg` | `78f` | PM8550B 的电池电压感测输入，板级接线与双串换算尚未实测 |

三路都使用 PMK8550 ADC5 Gen3 的绝对校准、1∶3 分压、缺省 15 微秒建立时间和 1360 倍抽取。[设备树检查](../scripts/nx729j-io-wiring.py)逐项核对节点名称、输入编号和分压，并拒绝新增的校准、建立时间、抽取和温控配置。

[原厂模块校验](../scripts/nx729j_ramdisk.py)在完整校验模块摘要后核对 `qcom-spmi-adc5-gen3.ko` 的通道表。低八位为 `8e` 和 `8f` 的输入均选择分压表索引 1、换算函数索引 5。`qcom-vadc-common.ko` 的对应分压为 1∶3，函数经跳转表进入 `qcom_vadc_scale_hw_calib_volt`。先将原始码乘 1,875,000 再整除 28,900，最后乘 3 得到输入端微伏数。例子中原始码 28,900 换算为 5,625,000 微伏。

有效正数码的数学上限是 6,377,658 微伏。对照[同机 Linux 项目](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/docs/BYPASS_CHARGING_REVERSE_ENG.md)的双串电池组实测 8.84 V，未经板级标定不能把任一输入直接当作整包电压，也不能自行翻倍或推算百分比。

## 电池服务

- A17 的 `vendor_boot.img` 与 `super.img` 中的 `vendor_dlkm_a` 逐字节比对了电池、调试、充电策略、ZTE 电源、IMEM、ZTE 杂项和两个 ADC 模块，八项一致。`battery_record_daemon` 和 `battery_stats` 使用相同的 Linux 电源服务属性，包括 `battery/capacity` 与 `battery/voltage_now`。
- `qti_battery_charger.ko` 和调试模块使用 PMIC GLINK，充电策略通过电源服务查询。未从这些模块找到独立读取实时电量的 SMEM 接口。固件里的 `PmSdamBm_GetSavedSOC`、`sdam_outdated` 涉及历史电量和有效期，不能证明当前电量。
- `modem.img` 的 `battmgr.jsn` 指向 `msm/adsp/charger_pd`，实例号 74。`adsp.b18` 包含 SH366003、bq27z561 和双串外部电量计的处理逻辑。固件支持这些型号，不足以判断本机实际安装哪一种。实时电量和整包电压优先使用 [PMIC GLINK 查询](../package/NxBatteryRead.h) 的 `0x30/4` 与 `0x30/7`。

## 验证范围

[主机换算模型](../package/NxAdcConvert.h)保留温度接口，电压结果单独保存输入编号和微伏数。只在同一次模拟转换正确结束并释放通道后才返回数值。零码、符号位置位、越界码和未核对通道均返回无效。采样仍要求独占两页和中断、确认没有其他用户、当前通道已空闲。手机上的观察器只读状态，没有接入这套转换流程。

[总线模型测试](../tests/nx729j_adc_convert.cpp)逐步模拟失去权限、总线故障、过期和忙状态。[独立换算测试](../tests/test_nx729j_adc_convert.py)对三路输入分别验证 65,536 个原始码，共 196,608 组，并同时复核已有热敏和结温换算。模拟结果不能替代真机电压实测。
