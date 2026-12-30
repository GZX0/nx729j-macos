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

## 独立 ADSP 电池模式的插拔处理

本节只适用于将来满足中断和共享资源条件、启动电池服务并允许发布电源的配置。日常配置不调用这条路径。两种配置共享根电源域通知函数，数据来源与时钟各自独立。

1. [PMIC 客户端](../package/NxBatteryProbe.h)依次查询电量、USB 在线状态、电池状态、电压、电流、温度。实际复现过在这六条回复之间收到 USB 变化通知后，旧实现仍可提交整轮数据。现在收到 USB 变化或外部、异常 UCSI 通知时，[周期采样](../package/NxBatterySample.h)会撤回对外读数。单纯电池通知和已匹配的 UCSI 命令完成通知不视为拔线。
2. 已发出的查询没有事务号，继续接收其回复。只在下一轮完整、未受干扰的读取结束后重新发布。[传输时序](../package/NxBatterySession.h)独立保留，以收完进行中的应答。[工作线程](../package/NxUcsiBridge.inc)取消已经排队但尚未发出的旧连接请求。
3. [系统电源服务](../package/NxPowerSource.inc)只在两轮不同时间、有效期内且 USB 状态一致时通知 XNU。电池放电时仍可能接有 USB。通知失败等下一轮再确认。服务注册和更新后再读一次缓存，阻止延迟期间已失效的数据进入供电通知。撤销或超时时回到未知状态，不生成一次虚假的拔线。此前已交付给系统的电池数值可能保留到下一次有效更新或原有 30 秒过期时间。

[真实 GLINK 队列的主机测试](../tests/nx729j_battery_sample.cpp)覆盖 5 种消息在 8 个时间点到达，包括最后一次属性回复后、同一轮接收中紧跟插拔通知。另测 UCSI、USB 电流及扩展电源请求排队后发生拔插。[电源服务测试](../tests/nx729j_power_source.cpp)覆盖从电池启动、接电但仍放电、重复采样、通知失败、注册期间数据失效与撤销。

## 日常模式的一次 SSH 验证

新内核启用后，先确认电量充足、Wi-Fi 和 SSH 稳定。经 SSH 在前台以管理员权限运行 [nx729j-ac-sync.sh](../scripts/nx729j-ac-sync.sh)。脚本拒绝参数与已启用 DSP 的电池配置，至多采样 30 次，间隔 2 秒，错误即停，不安装常驻任务。结束前恢复电脑直连并等待至少两次采样，避免系统停留在旧状态。

1. 直连电脑，观察 `input=usb`。拔线保持约 8 秒，观察 `input=battery`，再接回电脑。此步骤不接 Hub。
2. 对照每轮的 `pmset=ac` 或 `pmset=battery`。允许系统有短暂延迟。若始终显示 AC，记录为系统层未跟随，不能标记成功。
3. 结束 4 秒后，`sysctl -n kern.nxacsync` 应为 −1。再次检查 SSH、按键和显示计数，确认蓝牙、USB 主机及电池服务没有被连带启动。

主机用例覆盖两种初始电源、插拔抖动、读数过期、升压、时钟回退、数据接收和通知失败、权限与采样上限。[供电状态测试](../tests/nx729j_scpq.cpp)和[通知联测](../tests/nx729j_ac_bridge.cpp)使用模拟的硬件与系统服务。
