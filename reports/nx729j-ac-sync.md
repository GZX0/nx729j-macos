# NX729J 外部供电通知

## 真机基线

本轮 SSH 复测仍是 `9def95e`，未运行下述新接口。电脑直连时 PM8550B 的两条独立查询均报告 USB 供电，充电状态为 `disabled`。OTG 升压未开启，识别为 CDP。四项 3000 mA 是输入限流设定。实测电流、剩余电量及充满时间均未知，不能据此确认电池在充电或充电分离已开启。

| 参考状态 | CHGR | DCDC | USBIN | 来源 |
| --- | --- | --- | --- | --- |
| 电脑直连 | 87 | e2 | 11 | 本轮 SSH 复读 |
| 拔线 | 07 | 01 | 04 | 以往拔线实测。本轮未拔线 |

直连采样后 `kern.unixnu_pm_settings` 的 `ac` 短时为 1，过期后为 `na`。两次 `pmset -g batt` 都显示 AC Power。当前 `NxPowerSource` 数量为 0，`nxbat_start`、`nxbat_publish` 均为 0。单看 AC Power 不能证明系统能跟随插拔。

## 下一版的行为

在现有 ADSP、音频、USB 主机均关闭的日常配置上，[管理员接口](../package/NxHardwareControls.h)允许通过 `kern.nxacsync=1` 请求一次观察。参数 1 只代表发起采样。用户空间无法指定要报告的电源。开机、状态读取、普通账户及请求格式错误都不触发采样。

[电源识别](../package/NxAcSync.h)沿用 [SCPQ](../package/NxScpq.h) 观察通道。每次核实 PMIC 型号和映射，双读供电路径与升压状态。检测到超时、读数冲突、升压、休眠、共享通道繁忙或准备条件失效时停止。没有充电命令、供电切换、IRQ 确认或电池服务发布。

| 时序 | 处理 |
| --- | --- |
| 首次有效或电源变化 | 暂存候选值。 |
| 距上次完成至少 750 毫秒且本次完成时未满 4 秒 | 两次结果一致才确认。同一电源连续出现只通知一次。 |
| 通知失败 | 保留上次成功发送的值，需重新取得两次有效读数。 |
| 停止或过期 | 读回 −1。XNU 保留上一次通知，不合成拔线事件。 |

[电源策略](../package/ShengPowerPolicy.cpp)在观察通道和映射均释放后向 IOPMrootDomain 发送 `kIOPMSetACAdaptorConnected`，连接时加 `kIOPMSetValue`。这会请求 XNU 更新供电策略。系统接收通知、powerd 刷新和电池菜单显示需分别验证。参见 [XNU 根电源域](https://github.com/apple-oss-distributions/xnu/blob/main/iokit/Kernel/IOPMrootDomain.cpp)。

## 一次 SSH 验证

新内核启用后，先确认电量充足、Wi-Fi 和 SSH 稳定。经 SSH 在前台以管理员权限运行 [nx729j-ac-sync.sh](../scripts/nx729j-ac-sync.sh)。脚本拒绝参数与已启用 DSP 的电池配置，至多采样 30 次，间隔 2 秒，错误即停，不安装常驻任务。结束前恢复电脑直连并等待至少两次采样，避免系统停留在旧状态。

1. 直连电脑，观察 `input=usb`。拔线保持约 8 秒，观察 `input=battery`，再接回电脑。此步骤不接 Hub。
2. 对照每轮的 `pmset=ac` 或 `pmset=battery`。允许系统有短暂延迟。若始终显示 AC，记录为系统层未跟随，不能标记成功。
3. 结束 4 秒后，`sysctl -n kern.nxacsync` 应为 −1。再次检查 SSH、按键和显示计数，确认蓝牙、USB 主机及电池服务没有被连带启动。

主机用例覆盖两种初始电源、插拔抖动、读数过期、升压、时钟回退、数据接收和通知失败、权限与采样上限。[供电状态测试](../tests/nx729j_scpq.cpp)和[通知联测](../tests/nx729j_ac_bridge.cpp)使用模拟的硬件与系统服务。
