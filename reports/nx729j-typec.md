# NX729J 的 USB-C 角色识别

## 2c4d9ee 带电 Hub 与 HDMI 实测

三次 UCSI 1.1 查询均成功。电脑直连报告 `202b5a44`，带电 Hub 和显示器接入后两次均报告 `402b5a44`。PAN 已订阅，通知仍为零。低 16 位变化标志未清，角色交叉核对仍未通过。详见[接线、供电与回读记录](nx729j-online-2c4d9ee.md)。以下早期测试保留作对照。

## f87375e 本地进展与真机边界

2026 年 12 月 31 日通过 SSH 复查，手机仍运行 `afe4a8e`。ADSP 与 GLINK 都处于阶段 3，Wi-Fi 的 `err=0`。macOS 与 PMIC 均报告电量 100%、外部供电、电压 8746 mV、瞬时电流 0 mA、温度 36.0 °C。PMIC 的状态仍为充电。仅凭状态位无法判定此刻确有电流流入电池。

本次开机首笔 UCSI 在读出版本 1.1 后超时，仍为 `gen=1 err=2`。没有再次投递。最后的 CC2 受电记录已缓存约 48 分钟，不能用来判定当前数据角色。系统登记的 xHCI、USB 主控制器、设备和接口数均为 0。以下更改只在本地代码和模拟器中验证。

### 下次开机的顺序

1. 保持电脑直连。在分阶段内核已就绪、首次 IPCC 接管之前，管理员可通过 `sysctl -w kern.nxusbrails_sample=1` 请求一次只读观察。立即保存 `sysctl -n kern.nxusbrails` 或电脑端 `--hardware usb-rails` 的结果。接管后不要再提交采样请求，失败的请求可能清空旧缓存。
2. 按下节启动 ADSP 和 GLINK，核对完整电池采样。首次请求选 [端口工具](../scripts/nx729j-usb-role.sh)的 `staged-notify`。若失败，保留 `kern.nxucsi` 的阶段、CCI、回执与耗时，停止本轮端口请求。
3. 只有首次查询成功并且电池报告可发布，才可使用 [通知工具](../scripts/nx729j-pan.sh)的 `subscribe`。它为端口 0 申请一次订阅，持续到重启。默认的 `status` 仅读缓存。订阅成功时可能没有收到任何插拔事件。
4. 订阅后再换到带独立供电的 Hub。待 `pan=listening wait=0` 且 `notices=confirmed` 较上次增长，确认 `kern.nxalt` 是新的有效事件，再单独执行一次 `staged-sample`。新通知到达时，工作线程会撤销尚未发送的旧查询，先确认通知。旧角色立即失效。已发出而超时的事务不能重放。
5. 使用同一次端口采样的 `path`、`gate`、`usb2`、`usb3` 核对通道。电脑端 `--hardware usb-link` 只认可一秒内的本地采样，并要求前后两次 UCSI 报告有效且一致。更晚读取只能看缓存。单独记录控制器和设备数。

### 如何解释结果

| 输出 | 能确认的内容 | 仍需验证 |
| --- | --- | --- |
| `selectors=stable` | [供电检查](../package/NxUsbSharedRails.h)按 S6G、L15B、L15B、S6G 的顺序读取，器件、映射、就绪状态和电压选择寄存器一致 | 实际电压、共享供电归属及 L15B 同址冲突。仍禁止写入 |
| `path=device` | 端口协议和 CC 采样支持手机作 USB 设备 | 设备控制器和电脑端枚举 |
| `path=pd-host` | 手机受电，同时协议支持手机作数据主机 | PHY、DMA 隔离、xHCI 及 Hub 设备描述符 |
| `path=source-host` | 观察到手机已经供电，协议支持主机角色 | 供电保护、可用电流和主机控制器。本次代码不打开 VBUS |
| `path=blocked` | `gate` 指示未满足的条件，包括通知未确认、换线、时间顺序或方向冲突 | 不推断可用速率或显示能力 |

[路径核对](../package/NxHostPath.h)要求端口状态采样时间严格晚于通知。若同一毫秒内顺序无法区分，或者电源方向、工作模式正在变化，USB 和 DP 都不采用该通道分配。四通道 DP 占用全部高速线对时仍可保留 USB 2。两通道 DP 可与 USB 3 共存。两个 `usb` 标志都只描述协议允许的通道。

本地回归覆盖 104 个测试模块的 545 项测试。统一通道判断后复测 32 项，包含 [模拟 xHCI 联测](../tests/nx729j_usb_hub.cpp)的 108 种组合。联测覆盖两个方向、纯 USB、两种 DP 通道分配、三种模拟速度及五类中断条件。模拟器单独提供控制器和 DMA 使用权，真机没有取得这些权限。尚未验证 Hub 枚举、显示器识别或 DP 输出。

## afe4a8e 真机进展与 e3791c7 本地改动

2026 年 12 月 31 日，同一次开机中手动启动 ADSP、GLINK 和 macOS 电池服务。电脑直连约一小时后仍有 `adsp st=13 err=0 slave=6`。电量从 18% 升至 68%。最近 8 对 SSH 读数中，macOS 与 PMIC 在百分比、外接供电和充电状态上都一致。7 对的电压、电流和温度也完全相同。其余 1 对的电压和电流在两次读取间有变化。尚未核对拔线后放电及重新连接。

再次采样时，端口报告 CC2、受电、VBUS 存在，独立的 GPIO11 读数为 1。UCSI 首轮返回版本 1.1 后超时，`gen=1 err=2`。本次开机未重试。系统登记的 xHCI、USB 主控制器和设备数均为 0。DP 开关只读到部分状态，未设置通道。参见 [A17 与主线 Linux 的 UCSI 顺序核查](nx729j-ucsi-a17.md)。

### 下一版的在线验证

以下内核改动在本机提交 `e3791c7` 中，未装入当前手机。所有命令均需单独请求，启动不会自动执行。对照原有流程，首次查询可二选一。

1. 先按下文顺序等待 ADSP 和 GLINK 就绪。若已有完整的电池周期，可用 [供电工具](../scripts/nx729j-power.sh) 的 `usb-present`、`usb-type` 或 `usb-temp` 单项读取。用 [硬件工具](../scripts/nx729j-hardware.sh) 的 `input` 读取一对 USB 电压与电流。先等上一次结束，再发下一个请求。不同时间的读数不能合并成 PD 合同。
2. 保持电脑直连。建议新内核首次选 [端口工具](../scripts/nx729j-usb-role.sh) 的 `staged-notify`。要求完整 PMIC 会话、端口空闲、代次 0、版本尚未读取、门控值 1。内核收到显式请求 5 后先检查空闲 CCI，再设置命令完成和错误通知，收到零长度完成和独立 ACK 后才发送连接器 1 的 GET。沿用 4 秒总时限，刷新电池的调度周期不变。对照路径 `staged-sample` 保留原来的请求 1，跳过设置通知。两种路径都不复位 PPM。
3. 端口结果还需通过独立的 Type-C 核对。切换插头后，必须另取新一代 `staged-sample`。查询失败时只读 `usb-link` 或 `kern.nxucsi`。已发出的事务超时后，额外的供电读取也会关闭。例行电池采样独立继续。任何读数都不触发切换角色、对外供电、PHY 或 xHCI 初始化。

新失败报告中 `step=1..2` 是初次读及等待回复。3 至 10 依次是 GET、状态读、ACK 和 ACK 验证的发送与等待。11 至 18 对应通知配置的相同四个环节。0 表示没有活动事务。两个回执位 `get_rx` 和 `ack_rx` 仅描述正在处理的命令及其 ACK。切换到 GET 时重置回执位，保留整轮读取及通知次数。只有带协议头的有效读回才生成角色数据，通知本身不能生成角色。

## 0c35cef 电脑直连实测

2026-12-31，[分阶段 GPU 版](nx729j-online-0c35cef.md)已经包含 UCSI 代次字段和排队时效检查。实测到 CC2、GPIO11=1、VBUS 在，手机作为受电端。APSD 为 CDP，输入限流 1500 mA，OTG 关闭，充电控制器为 disabled。不能据此推算电池电流、PD 合同或数据方向。

```text
stages pdc=2 adsp=4 glink=4 ucsi=4
connector=offline gen=0 diagnostic=0
typec_cache_ms=546 st=2 cached_cc=cc2 cached_power=sink cached_vbus=present
matched_data_role=unknown
registered xhci=0 controllers=0 devices=0 interfaces=0
```

[ADSP 中断复查](nx729j-pdc-next.md)未通过，尚未启动 GLINK 或请求 UCSI。端口缓存有 `ucsi_gen=0`，没有有效回包。保持 `usb=0`，未连接 Hub 或显示器。下次先验证 READY 和 GLINK，再尝试同一次插入期间的 UCSI 查询。

资源预览 `vrm=3b bcm=7f vrm_check=005000 applied=0` 对应 [L15B 名称冲突](../package/NxIoPlan.h)。另一个名称指向同一 16 字节 VRM 地址组，具体名称及偏移未记录。L15B 涉及 eUSB2、无线和音频。不能据此判定电压或归属，未改变共享电源。该冲突与前述 ADSP 退出之间没有已证实的因果关系。

### 7736e9d 的同址冲突实测

本次实测中，`kern.nxio_plan` 返回 `vrm=3b bcm=7f vrm_check=005000 l15b_first=other@0`。同一 16 字节 VRM 地址组的首个冲突项偏移为 0，名称未被识别。还可能有其他冲突项。电源状态和归属均未知。

- 只保留符合调压器命名规则且填充合法的短名称。其他名称写成 `other`。表类型或高位地址不属于本组的写成 `cross`。
- 检查沿用同一份 cmd-db 副本，不追加硬件访问。未开启电源申请，拒绝位保持不变。旧内核仍可读取。电脑端拒绝标志冲突、将自身作为对端、名称超长或包含额外文字的记录。

### 后续源码的附加数据核对

Linux 6.18 的 [VRM 时钟名称](https://github.com/torvalds/linux/blob/v6.18/drivers/clk/qcom/clk-rpmh.c#L374-L385)和 [SM8550 时钟表](https://github.com/torvalds/linux/blob/v6.18/drivers/clk/qcom/clk-rpmh.c#L659-L676)共同确认了 `clka1` 至 `clka4`、`clka6` 至 `clka8`。后续版额外识别这七个名称，仅接受完整匹配和正确的零填充。其他未知名称仍遮蔽为 `other`。并无实机证据表明本次冲突是时钟。

只在同 VRM 表的零偏移冲突中，追加 `l15b_aux`。例如模拟值 `4:1/4:1/equal` 依次给出目标和冲突项的附加数据长度（十进制字节数）、首字节低四位（十六进制），最后给出两者的关系。长度不足 4 时用 `-` 隐去类型。无法唯一定位目标或数据越界时返回 `na`。

| 关系 | 含义 |
| --- | --- |
| `shared` | 两项指向同一段附加数据，长度相同且至少 4 字节 |
| `equal` | 两项起点不同，长度相同且在 4 至 8 字节之间，逐字节相同 |
| `diff` | 两项长度均至少 4 字节，长度不同或完整比较发现差异 |
| `opaque` | 至少一项过短，或起点不同且等长超过 8 字节，未作完整比较 |

所有结果均继续拒绝 L15B。即使附加数据相同，也无法据此确认共享电源的使用权限。以上核对不读取额外硬件寄存器，不发送 RPMh 请求。

## e495789 电脑直连实测

2026-12-30，手机已正常启动并自动联网。[ADSP 启动前检查](nx729j-pdc-next.md)在 INTID261 挂起时终止。没有发出 GLINK 或 UCSI 请求。五次读取均为 `cc=cc2 power=sink vbus=present data=unknown dp=inactive`。其中一次 eUSB 中继器读取出现 `spmi=00000009 apid=633 ppid=7fd reg=e8`，其后恢复为 `eusb=unforced`。没有证据将这次短暂的读错与 ADSP 的退出关联。

当前镜像为 `usb=0`。已确认的功能限于检测外部供电与插头方向。本轮未测试 Hub 或显示器。后续先验证 READY、GLINK 和新一代 UCSI 端口回复，再分别验证 PHY、DWC3、受限 DMA 和 xHCI 枚举。DP 还需要验证替代模式协商、信号切换与显示链路。

### 同次开机的 SSH 复查

[本地工具](../scripts/nx729j-live.py)增加 `--hardware usb-link`。一次只读会话先后核对 PDC、ADSP、GLINK、UCSI 控制状态和缓存时间，中间统计系统已发布的 USB 节点。没有调用硬件探测、触发角色协商或传出外设名。下列数据来自同一次查询，端口缓存距读回约 1.1 秒。

```text
stages pdc=2 adsp=4 glink=4 ucsi=4
connector=offline gen=0 diagnostic=0
typec_cache_ms=1114 st=2 cached_cc=cc2 cached_power=sink cached_vbus=present
matched_data_role=unknown
registered xhci=0 controllers=0 devices=0 interfaces=0
```

单独采样还得到 `5147/02ae sink=02 sm=39 misc=ab in11=1 cc_match=1 tune=08/03/05 profile=linux`。GLINK 与 UCSI 的控制值 4 源于前级保护退出，没有发出后两级请求。当前接线能证明手机受电，不能证明电池在充电，亦未建立 USB 数据连接。

本地新代码增加 `ucsi_gen`，区分两次插入时相同的状态字。被动查询只有在完整的同代非诊断回包、三段就绪、端口采样不足 1 秒且不早于回包、GPIO11 和 CC 方向一致、PMIC 原始状态与角色和终端电阻一致时，才显示匹配的数据角色。刷新时间取整允许 1 毫秒偏差。过流、供电异常或缺少代次均返回未知。此跨查只用于诊断，不授予硬件访问权限。e495789 仍缺 `ucsi_gen`。

## f66edbc 与 7ecc54f 的分阶段验证

2026-12-30，电脑直连手机。f66edbc 的 [PDC6 使能读回成功](nx729j-pdc-next.md)，ADSP 在申请供电资源时退出。7ecc54f 已通过供电申请、DTB 认证和固件装载，停在主 DSP 复位前检查。手机仍为 `cc=cc2 power=sink vbus=present in11=1 cc_match=1`。GLINK 尚未协商，`ucsi=offline gen=0`，数据角色未知。两版都没有打开 xHCI 或 DP。

### 在线验证顺序

| 前提 | 动作 | 通过条件 |
| --- | --- | --- |
| ADSP 启动请求已接受 | 等待工作线程 | `nxadsp_start=3`、`nxglink_start=1`、`adsp st=11 err=0` 且 slave READY 置位、fatal 清零 |
| 已就绪 | 单独请求 GLINK | `nxglink_start=3` 且 `nxucsi_start=1`。只观察到 GLINK 版本协商还不够 |
| 电脑直连 | 在 SSH 管理会话运行工作区 [nx729j-usb-role.sh](../scripts/nx729j-usb-role.sh) 的 `staged-sample` | 只发送一次 GET 请求，同一代次收到 ACK 后读到新状态，UCSI 回包为 1.1 或 1.2，年龄小于 4 秒 |
| 非诊断模式 | 工具自动做一次独立的 Type-C 读取 | 读取前后版本、代次、状态字一致，GPIO11 与 CC 方向吻合，VBUS、受电方向与角色无矛盾。诊断模式只验证通信 |
| 电脑直连一轮通过 | 接带 PD 供电的空 Hub，待端口稳定后再显式采一次 | 使用新的代次。即便两次都是受电，也应区分电脑对应的 device 和 Hub 可能对应的 host |

该脚本由电脑发送到手机的 shell，更新脚本无需构建内核或安装系统服务。默认 `status` 只读缓存。旧 `sample` 使用 `kern.nxucsi_query`，分阶段内核只接受 `kern.nxucsi_start`。脚本不会自动从一类接口转试另一类，不会开启 ADSP、GLINK、VBUS 或改变数据角色。首次采样后可以显式请求下一个代次。发生超时、协议错误或代次变化时停止。结果中 `nxbat_publish=1` 只表明已有可发布的电池读数，无需发布即可核对端口。

本地后续代码单独处理发包前的排队过期。排队达到 1 秒且能够证明请求从未提交、代次和链路未变、无错误时，允许下一次人工查询。已发包超时、异常或无法证明未发出的请求仍保持封闭。脚本不自动重发。旧内核无 `ucsi_gen` 时，主动采样仍按旧协议核对前后两个独立的 UCSI 回包。新版有该字段时须与本轮代次完全一致。

### 当前能验证的范围

UCSI 的 host 回报仅说明数据角色。实际识别 Hub 还需要手机专用的 PHY 供电与方向管理、DWC3 主机模式、SID 0x40 的受限 DMA 映射以及 xHCI 枚举。接入带 PD 供电的 Hub 时优先保持手机受电。先验证外设描述符，再验证键鼠。DP 另需模式通知、通道分配、HPD 和链路训练。不能以插头方向或 VBUS 存在推断枚举成功。

## 8efec2c 的电脑直连结果

2026-12-30，手机进桌面后自动联网。通过 SSH 在 [PDC6 引脚试验](nx729j-pdc-next.md) 前后均采到 `cc=cc2 power=sink vbus=present in11=1 cc_match=1`。USB 数据角色为 `unknown`，DP 为 `inactive`。试验后仍为 `nxbat_start=4 nxbat_publish=0 ucsi=offline gen=0 version=0000`。未请求 UCSI GET、USB 主机切换或 DP 输出。当前不需要插拔 Hub。下表的协议修正已经随内核启动，尚待 ADSP 就绪后的真实消息验证。

## 已部署的红魔协议修正

2026-12-30，使用用户提供的 HyperOS 4 移植包 `vendor_boot.img` 核对。[模块检查器](../scripts/nx729j_ramdisk.py)现验证 17 个模块的指纹，包括本轮新增的 `ucsi_glink`、`qrtr` 和 `sysmon_subsystem_stats`。这三项的关键字段另有 23 个单独的修改拒绝测试。未在手机加载 Android 模块。

| 本地提交 | 证据与修复 | 仍需上机验证 |
| --- | --- | --- |
| `553be24` | A17 的 QRTR 和 [Linux 6.18](https://github.com/gregkh/linux/blob/v6.18.66/net/qrtr/af_qrtr.c)都将流控确认发回原发送端，正文标识原接收端。[QRTR](../package/QcomQrtr.c)原先把确认发到控制端口，可能导致对方停止继续发送。现接收 v1 和线值为 3 的 v2，仍以 v1 发出。 | 确认服务发现和传感器长序列收包。Wi-Fi 使用独立的实现。 |
| `8a8613b` | A17 的 `ucsi_callback` 对 24 字节通知在偏移 12、16 读取 CCI 和努比亚方向码。旧版把后者按上游 receiver 解释，CC1 和 CC2 均被当成坏包。[新实现](../package/NxUcsi.h)接受 0、1、2，核对 GET 和 ACK 阶段。只用 READ_BUF 确认结果。 | 核实实际 UCSI 版本、响应长度和端口状态。不会根据方向码推断供电、角色或接通 DP。 |

在手机的 ARM64 用户态运行了 GLINK 双端、UCSI、QRTR 和电池模拟。有效完成通知应保留周期供电样本。手动 USB 电压、电流查询与 UCSI 仍互斥。错相通知、插头方向中途改变或连接器变化会使结果失效。手机当前内核仍停在 ADSP 之前，尚未收到真实 UCSI 回包。

## ADSP 与 UCSI 的通信进度

2026-12-30 已部署 `70fd20c`。通过 SSH 单独接管 IPCC，随后测试保持屏蔽的 GIC518。在父线试验前后都读到 `sink=02 sm=39 misc=ab in11=1 cc_match=1`，电脑直连、CC2 受电。端口的 USB 数据角色仍为未知，DP 未启用。试验后 `nxbat_start=4`，`ucsi=offline gen=0 version=0000`，IOUSB 主机设备数为 0。此阶段没有发起 UCSI GET、打开 USB 主机或要求用户接入 Hub。详见 [中断实测结果](nx729j-pdc-next.md)。

## 100eb67 的对照结果

2026-12-30 的在线版 `100eb67` 已在真机启动。电脑直连时读到 `sink=02 sm=39 misc=ab`，CC2、VBUS 存在、手机受电。GPIO11 两次独立采样均为 1，方向一致。USB 数据角色未知，DP 未激活，IOUSB 上的主机外设数为 0。主机控制器启动参数为 `usb=0`。已将这次连接的读数加入[方向与数据角色测试](../tests/nx729j_typec.cpp)。

SSH 提交 `kern.nxucsi_query=1` 返回 `value is not available`，退出码 1。前后均为 `ucsi=offline gen=0 version=0000 err=0 window_ms=0`，未产生新的 UCSI 事务。当前 `nxbat_start=1`，按 [nxManualSubmit](../package/NxUcsiBridge.inc) 的准入条件，必须先到 3 才能排队。这里的 `err=0` 只表示没有远端事务错误记录。先要通过 [PDC6 和共享资源检查](nx729j-pdc-next.md)，再验证 PAS、SMP2P READY、GLINK、QRTR 和 `msm/adsp/charger_pd`。下表来自内存中的双端协议测试。

| 环节 | 已在主机复现的问题 | 修改后的行为 |
| --- | --- | --- |
| [GLINK](../package/QcomGlink.c) | TX 队列满时丢失 RX_DONE，四个接收缓冲都可能被占住 | 记录未发的回执，队列腾出空间后补发。对端关闭或重开通道时清掉旧回执。 |
| [UCSI](../package/NxUcsi.h) | GLINK 已确认写入，但控制器仍显示上一条 ACK 或 GET 结果 | 只对相同的旧 CCI 和相符的状态数据延迟 50 毫秒复读。4 秒总期限不变，不重发 GET 或 ACK。 |
| 请求排队 | 发送前无空位或错过最后一毫秒，导致后续人工查询一直失败 | 未发第一条读请求或空闲回执已收且尚未发送 GET 时，可让请求过期。已投递但回执不明、链路故障和协议错误仍然停止。 |
| 电池与端口 | 任一电池属性超时都会挡住 UCSI。六项成功但耗时较长时，端口查询窗口也可能已用完 | 计算下次刷新时间以末项完成为准，电量新鲜度仍从收到容量时计算。首次属性超时可进入下面的独立诊断流程。 |

Linux 的 [PMIC GLINK 定义](https://github.com/gregkh/linux/blob/v6.18.66/include/linux/soc/qcom/pmic_glink.h)将电池、UCSI、PAN 分给 32778、32779、32780。依照 [PMIC 通道](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/pmic_glink.c)和 [UCSI 传输](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi_glink.c)，首次周期采样的某项 GET 已发出并超时，且通道和服务仍稳定时，永久停止该轮及后续电池 GET，丢弃迟到属性。只接受手动 UCSI 查询。若从未投递、域中断、连接更换或 QRTR 钩子失效，不启用这条路径。

`kern.nxucsi` 末尾的 `diagnostic=1` 表示仅验证报文。工作线程必须在最近一秒确认原通道仍在线。[查询脚本](../scripts/nx729j-usb-role.sh)此时跳过本地 Type-C 采样。即使返回 `ready`，也不向 USB 控制器发布角色，不打开 PAN、切换 PHY、升压或发布电池。正常模式仍需本地引脚和端口状态交叉验证。

[双端测试](../tests/nx729j_battery_sample.cpp)逐一模拟六项属性超时、跨越期限的回包、查询发出前的插拔、延迟和通道失效。正常 GET 加 ACK 需要 5 个请求包。两次旧回执使其增加到 7 个，写命令始终只有 2 个。[传输测试](../tests/nx729j_glink.c)覆盖复用与不复用接收缓冲、部分释放和通道重建。手机上的 PD、Hub 枚举和视频输出仍待验证。

## 红魔量产包的连线复核

在仓库运行 `python scripts/nx729j-io-wiring.py <ROM目录>`。该[检查器](../scripts/nx729j-io-wiring.py)仅读取本地 vendor_boot.img 和 dtbo.img，可附加 `--modules-load <提取出的modules.load路径>`。不会装载设备驱动，不写手机。对子节点、外部符号、局部 phandle 和修正偏移逐项核对，未执行完整 DTBO 合并。即便结果符合，也需通过真机确认引脚归属和供电。

HyperOS4 Release 重新核对结果为 7 份基础树、29 份覆盖层，唯一同时声明红魔开关和风扇的覆盖层索引是 14。片段 20 和 21 通过端点互相连接 USB0 和 UCSI。后者与 Alt Mode 均在 LPASS 的 PMIC_RTR_ADSP_APPS 下，保护域为 msm/adsp/charger_pd。DP 两份配置中的 L3E、L3F、L1E 请求分别为 1.200、0.912、0.880 V。USB0 使用 SPI 133（中断 165）和 SID 0x40。IOVA 地址池从 0x90000000 开始，长度 0x60000000，仅描述总线地址空间。不能据此直接映射等长物理内存。

同一 ROM 的 vendor_dlkm_a 模块清单已单独核对。其列出风扇、LPG 和 RTC6226 模块，[共享 L16B 的电压冲突](nx729j-fan.md)仍未消除。

## USB 输入与 OTG 升压

手机运行的 `9def95e` 已能在 ADSP 和音频关闭时独立[读取 PM8550B](../package/NxScpq.h)。手动 `sudo sh scripts/nx729j-hardware.sh supply` 提交一次 `kern.nxprobe=17`。普通 SSH 的 `--hardware supply` 和 `sysctl -n kern.nxusbsupply` 仅读上次快照，插拔后需要重新采集。

读取顺序依据 [Kohala 寄存器表](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_driver.c#L111-L165)、[DCDC 状态](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_dcdc.c#L90-L171)和 [USB 检测](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_usb.c#L259-L323)。只读取两轮实时状态。所有权、芯片身份和供电路径必须稳定。多项在同组前后复读。不会启动 APSD、修改限流、切换角色或开启升压。

| 字段 | 来自 PM8550B 的页与偏移 | 含义与限制 |
| --- | --- | --- |
| path | 726/06、727/0b、729/10 | 充电器、DCDC 和 USB 实时输入共同判定供电路径，独立于电池充电阶段 |
| otg | 727/0d 低三位 | 0 关闭、1 开启中、2 开启、3 关闭中、4 故障。无法证明线端电压、伙伴角色或数据链路 |
| apsd_port | 729/0a、0b | 仅在受电、升压关、检测完成且未见源端变化时解释。从位 6 至 0 取最高有效位。位 7 是限流覆盖标志。结果与 PD 协商、枚举速率无关 |
| icl_ma | 727/06 至 09 | 依次是最大值、自动限流后、硬件温控后、最终限流，步长 50 mA。仅在供电稳定且每项均在 0 至 5000 mA 时换算。实际充电电流仍需电量计 |

[主机验证](../tests/nx729j_scpq.cpp)覆盖 44 个读取位置的超时、拒绝、数据变化、APID 重复和休眠，遍历 255 种有效字节与 65025 组检测状态及结果。旧的充电探针保留原来的访问顺序和缓存。新快照不用作供电授权，不改变系统电源策略。

## 待上机的端口通知

已加入[端口 0 的通知订阅](../package/NxAltNotify.h)，对照红魔项目使用的 [Linux 6.18.66 请求](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/pmic_glink_altmode.c#L108-L143)和[确认](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/pmic_glink_altmode.c#L207-L246)。UCSI 使用 32779，PAN 使用 32780。只有管理员明确写入 `kern.nxpan_enable=1`，已有的 ADSP/PMIC 会话在线、完整周期电池采样结束并有空闲时间，才会排队订阅一次。本项不会启动 ADSP。日常配置仍为关闭，尚无实机回执。

已订阅时，工作线程在收到端口 0 通知后排队发送 PAN_ACK，允许电池刷新期间继续确认。一次只等一条无编号回执。仅接受对端的 12 字节头或带零返回码的 16 字节回执，这两种长度需再由真机核实。超时、链路中断、错误回执或队列溢出时停用该会话的主动请求。PAN 不接管引脚、供电或 PHY。

运行 `sh scripts/nx729j-usb-role.sh status` 查看缓存。`pan=listening` 表示订阅收到回执。`notices` 和 `confirmed` 分别统计本次订阅后的端口通知和已确认数。`kern.nxalt` 单独显示最近的事件。两项都不能证明外接屏出图。发生端口事件或 USB 供电通知时，撤销已有 UCSI 角色。若 GET 已投递，先完成本次应答处理再丢弃结果。避免换线后继续沿用上一个 Hub 的主机角色。

USB 供电通知、非命令产生的 UCSI 门铃、断开、PD 复位、活动模式或伙伴改变都会撤销旧 PAN 的方向和 HPD。`reason=change` 表示观察到变化，`reason=frame` 表示收到损坏的消息或通信失败。两者都保留真实事件数和时间。收到新 PAN 前，即使同一毫秒里 UCSI 又读到同样的设备，也不给出 AUX 或 QMP 路由。截断或类型错误的 PAN 不发 ACK，已启动的订阅停止。正常 GET 和 ACK 伴随的 24 字节门铃仍须用后续 CCI 核对。排队超时不会重新发布上一次的角色或电流。[本地回归](../tests/nx729j_battery_sample.cpp)通过两端 GLINK 队列测试断开、重连、换向、丢包和电池刷新。

## Hub 和外接屏

### 2026-12-30 带电 Hub 翻转实测

手机运行 `9def95e`。先直连电脑，再接入已从 PD IN 供电的同一台 Hub，最后只翻转手机端插头。Hub 未接 HDMI、电脑或下游外设。每个方向分别在读取供电和引脚状态前后核对一次 Type-C，前后结果一致。以下代次为手动缓存 `kern.nxcache` 的编号，不代表 UCSI 协商次数。

| 接线 | CC 与 GPIO11 | PMIC sink / sm / misc | 对端 Rp | APSD 状态 / 结果 | 四项输入限流 |
| --- | --- | --- | --- | --- | --- |
| 电脑直连 | CC2 / 1 | 02 / 39 / ab | 3 A | 01 / 04，CDP | 均为 3000 mA |
| 带电 Hub，缓存 37 | CC2 / 1 | 08 / 19 / ab | 默认 | 21 / 10，float | 均为 1500 mA |
| 同一 Hub 翻转后，缓存 42 | CC1 / 0 | 08 / 39 / a9 | 默认 | 21 / 10，float | 均为 1500 mA |

- 三组均为 `power=sink vbus=present path=usb otg=disabled`。Hub 两面均能供电。APSD 的 `float` 是检测分类，不能据此否定 VBUS。四项限流来自控制器设置，实际输入电流、PD 合同和电池电流仍未知。
- SCPQ 三组均为 `phase=disabled chgr=87 en=00 ibat=05 dcdc=e2 usb=11`。电池服务未发布。中继均为 `unforced rep=0b0e/80/80/00/00 tune=08/03/05 profile=linux`。未启动充电、OTG 或切换中继。
- 两个方向均为 `ucsi=offline gen=0 version=0000`、`data=unknown`、`alt=offline port=0 events=0`。IORegistry 内 AppleUSBXHCI、IOUSBHostDevice 和 IOUSBHostInterface 数量均为 0。翻转前后 Wi-Fi 和 SSH 可用。尚未枚举 Hub，也未验证 DP 或 HDMI 输出。
- 两次 `DPSW st=partial`，GPIO11、90、91 配置均为 1。GPIO11 随 CC2 → CC1 从 1 变成 0。GPIO90、91 未配置为输出，故 `en_latch=na mode_latch=na aux_latch=unknown applied=0`。方向对应关系只在本次接线中得到验证。

### 下版的方向核对

[端口采样](../package/WifiProbe.cpp)在读 PMIC 前后各核对一次 [GPIO11](../package/NxDpRoute.h)。只读取实测配置为 1 的输入，检查配置及电平复读是否一致。手动端口结果增加 `in11` 和 `cc_match`，后者的 1、0 和 na 分别表示相符、冲突和无法核对。空口的低电平不能说明连接在 CC1。引脚无效或与 CC 冲突时，保留可信的供电观测，数据角色保持未知，不提供 QMP 接线依据。若休眠或 Wi-Fi DMA 不再就绪，停止提交后续 SPMI 读取并丢弃该次结果。

[SSH 检查脚本](../scripts/nx729j-usb-role.sh)在存在新字段时要求两项齐全，按 CC 方向重新核对电平。仍接受同时缺少两个字段的旧内核报告。不会从另一次 dpsw 查询补值。[DP 开关主机模型](../tests/nx729j_dp_route.cpp)在换向、使能和回读时复查 GPIO11，方向变化时停止接通或在仍持有引脚时隔离。手机未启用开关写入。

[端口入口测试](../tests/nx729j_port_bridge.cpp)从源码提取 `nx_port_status`，保留实际通道检查，用模拟映射、UCSI 和底层字节交易覆盖 46 种情形，包含 16 个读取位置分别失去唤醒状态和 DMA 就绪状态。[Type-C](../tests/nx729j_typec.cpp) 和 [SCPQ](../tests/nx729j_scpq.cpp) 模型已加入两面的实测样本。测试中的 PD 数据主机状态为人为构造。以上改动尚未加载到手机。

### 早期对照和板级连线

2026-12-29 13:35 UTC 的接线经机主确认是电脑直连。CC2 受电，`sink=02 sm=19 misc=ab src=00`，此前同样接线记录过 `sm=39`。两次都观察到 Rp 3 A 和 VBUS。SCPQ 同次为 `chgr=87 en=00 ibat=05 dcdc=e2 usb=11`，USB 输入有效，充电阶段为 disabled，零电流位为 1，强制置零位为 0。实际电流还需要电量计，无法从这组标志判定充电分离、PD 合同、主机角色或 USB 速率。当时未接带外部供电的 Hub。MISC[7] 在空口和电脑直连时均出现，仅保留原始位。

新一轮 SSH 对照仍为电脑直连 CC2 受电，`ucsi=offline`、`alt=offline port=0 events=0`。IORegistry 未发现 AppleUSBXHCI 和 IOUSBHostDevice。此前接无外部供电 Hub 未获得稳定的 CC 结果。尚未确认手机对外供电，也未验证 USB 外设枚举或 DP 图像。

红魔同机 [Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L109-L141)在 PMIC GLINK 下定义双电源和双数据角色，方向输入为 TLMM 11。USB2 接 DWC3 和 PM8550B 中继，USB3 与 DP 共用 QMP PHY。端口角色协商、USB 主机枚举和 DP 链路训练需要分别验证。

新版 HyperOS4 的 7 个基础树均有 `i2c@988000/fsa4480@42`。DTBO 第 14 项的 `__fixups__.fsa4480` 指向片段 24、36 的 DP AUX 切换器，`__fixups__.tlmm` 另指向片段 61 的 `nubia,usb_switch_dp`。该节点指定 GPIO90 为使能，GPIO91 为模式。GPIO90 在平板的音频驱动上用作功放复位。两机虽有相同的 FSA4480 地址，外部控制线路不能照搬。

已核对原机 `msm_drm.ko` 的 `dp_altmode_notify`、`dp_aux_configure_aux_switch` 和 `dp_switch_event`。实际 AUX 切换经过红魔的两根 GPIO。该模块注册了 FSA4480 通知，在上述路径未调用 `fsa4480_switch_event`。按设备树的 phandle 直接沿用小米平板的 FSA4480 和 PS5169 操作会遗漏这一步。对应模块 SHA-256 为 `1737d40adf97779c3b33c317c90ae6ba38699fc8cd997a4b396eca9374e976fc`。

| 通知 | GPIO90 | GPIO91 | 含义 |
| --- | --- | --- | --- |
| 正插，方向 0 | 0 | 0 | normal |
| 反插，方向 1 | 0 | 1 | reverse |
| 断开 | 1 | 保持 | isolated |

手机上的 [dpsw](../package/NxDpSwitch.h) 由 `sudo sh scripts/nx729j-hardware.sh dpsw` 触发，普通用户可读 `kern.nxdpsw`。对 GPIO11、90、91 正反向复读。仅当方向和归属符合要求时读 GPIO11 输入和 GPIO90/91 输出锁存位。GPIO11 复用为 PHY 等功能时显示 na，仍可单独判断开关。插拔期间读数有变化时丢弃整组。电脑端使用 [SSH 读取工具](../scripts/nx729j-live.py) 的 `--hardware dpsw` 从缓存复算 `aux_latch`，核对低电平有效的使能位和方向，不接管引脚。

[开关时序](../package/NxDpRoute.h)在同一把锁下取得通知和角色样本。`kern.nxalt` 的 `aux_target` 仅给出目标方向。需已确认端口通知、未过期的 UCSI、DP Alt Mode 伙伴和 PD 模式一致。允许从供电 Hub 受电。没有 USB 数据功能的纯 DP 适配器可以单独判断。HPD 低时不能读显示器。切换过程先隔离、后换向、再接通，每步复查归属与回读，失去归属立即停止。预先由固件接通的开关不能直接接管。此时序只做了主机模拟，当前没有给它分配可写引脚。`applied=0` 表示本驱动没有执行切换。缓存分次采集，切勿仅凭数值相同判断本次插入成功。

[DP 通知解析](../package/NxAltMode.h)对端口 0 分开记录断开、HPD 低、DP、过期和无效。检查方向、SVID、引脚分配和 IRQ，撤销不可靠的旧 HPD。C/E 与 D/F 分别对应四通道和双通道分配，仅代表收到的通知。尚未在手机上订阅新事件、读取 EDID、执行链路训练或输出视频。下一轮应分别核对 UCSI、插拔与供电、xHCI、Hub 设备和 DP Alt Mode，再验证 AUX 及 EDID。

## 受限的 USB Hub 枚举

[红魔 8 Pro 官方规格](https://eu.redmagic.gg/pages/redmagic-8-pro-specs)的 Ports 栏列出 USB 3.1、Type-C 和 DP，未注明 Gen 1 或 Gen 2。HyperOS4 的 7 份基础树均为 `maximum-speed = "super-speed-plus"`，覆盖层 14 未降速。USB 2.0 经独立 eUSB2 路径，USB 3.x 经 0x088e8000 的 SM8550 QMP 与 DP 共用高速通道。USB 2.0 最小 Linux PE 的限制仅适用于那个启动配置。实际连接速度要看端口训练结果。

[xHCI 布局与能力](../package/NxXhci.h)按 Supported Protocol 定位同一接口的两个根端口，支持反向编号、32/64 字节上下文、0 至 25 个 4 KiB 暂存页。按 [Linux 6.18.66](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/host/xhci-hub.c) 的速率表识别 480、5000、10000 Mbps。只接受单通道对称 USB 3 速率，拒绝未知或双通道模式。USB 2.0 仅对已确认供电且稳定连接的根端口发起复位。USB 3 只等硬件训练到 U0，不触发复位。

[一次性探测](../package/NxHub.h)用 SID 0x40 的独立 128 KiB 映射，单插槽、单事件段、轮询，无中断。依次进行 No Op、Enable Slot、Address Device、读取 18 字节设备描述符。仅对 Hub 再读 9 字节配置头和限定长度的配置体，最后 Disable Slot 和停机。三次控制传输使用独立 TRB，校验完成指针、周期位、槽、端点、地址和包长。插入代次改变时只允许停机，控制器归属丢失时停止访问。停机不能确认时标为 Retain，仍须固定所有 DMA 页。

[配置解析](../package/NxHubConfig.h)只接受一个 Hub 接口。USB 2.0 高速模式检查 25 字节的无 TT 或单 TT 配置，或带第二种接口设置的 41 字节多 TT 配置。USB 3.x 检查 31 字节配置，要求中断 IN 端点和 SuperSpeed 附属描述符。两次读到的头必须逐字节一致。以 2 或 8 mA 为单位换算声明的最大取电量，仅代表设备的配置声明。没有读取设备名称或序列号。参照 [Linux 的 hub_probe 和 hub_configure](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/core/hub.c#L1860-L2016)，端口数和下游开关要等到设备配置完成后才能核实。当前未发 SET_CONFIGURATION，未向下游供电，未注册 AppleUSBXHCI。

### 独立供电 Hub 的端口调查

上面的默认 `run()` 保持在 Addressed 阶段。仅主机测试使用独立的 `runExternal()`，限定为 PD 受电、USB 数据主机、外部供电的已知 Hub。平台须单独验证外部电源、保护、空载条件和功率预算，并在每次访问前后重新核实授权，不能依靠设备自报的标识和额定取电量。手机上没有这个授权入口。某些 Hub 配置完成后会自行给插座供电，即使没有发出端口电源指令。

针对 USB 3.x，授权后、配置前按 [Linux BOS 的二次读取](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/core/config.c#L1076-L1148)检查 5 字节头、总长、完整能力列表和前缀。单次最多 256 字节。5 Gbps 需要 SuperSpeed 声明。10 Gbps 还须在 [SSP 子链路属性](https://github.com/gregkh/linux/blob/v6.18.66/include/uapi/linux/usb/ch9.h#L991-L1030)里找到同一设备速率编号下对称的收发能力，每向单通道可达 10 Gbps。双通道各 5 Gbps 不满足此条件。设备内的编号不能直接与根端口的编号比较。最终速率始终取自协商完成的根端口，未查询序列号，报告不保留 BOS 中的设备标识。若能力不符，在 SET_CONFIGURATION 前停止。

1. 确认当前配置为零，自供电状态有效。依照 [xHCI 端点初始化](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/host/xhci-mem.c#L1401-L1504)，仅给默认接口的中断 IN 端点留一个空环，不提交中断传输。验证端点和插槽上下文后，主机模型向设备发送 SET_CONFIGURATION 并核对配置及供电。
2. 对照 [Linux Hub 描述符](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/core/hub.c#L416-L446)和[端口位定义](https://github.com/gregkh/linux/blob/v6.18.66/include/uapi/linux/usb/ch11.h#L115-L220)。高速 Hub 先读 9 字节，超过 7 口则按实际长度复读并核对前缀，最多 31 口。SuperSpeed 固定读 12 字节，最多 15 口。核对中断位图容量、不可拔端口、逻辑开关和过流保护方式，记录上电等待时间、TT 时间或链路延迟。
3. 按端口号正序、逆序各读一遍，开始、中间、结束都复查自供电、配置号和 Hub 状态。两个样本的状态字和变化字要完全一致。只有相同的历史变化位可以保留，不能据此认定发生新插入。USB 2 电源是位 8，USB 3 为位 9。不会复位下游、写端口电源或清除变化位。短时间双读只能排除观察到的变化，无法替代 [Linux 的连接去抖](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/core/hub.c#L4705-L4740)或证明有键鼠可用。
4. 正常完成时先撤销设备配置并回读零，再撤销主控制器的端点配置，最后禁用插槽并停机。若下游采集中途改变，返回 `PortChanged` 并在供电、授权及端点正常时撤销配置。上游断线、过流、失去授权、丢失供电或传输异常后不再发控制请求。若设置过配置但未证实撤销，保留 `configurationUnresolved`，不发布端口或速率。控制器停机也不能证明外设已解除配置。

主机模拟核对中断端点的轮询间隔、每服务间隔最大负载、突发数及出队指针周期位。覆盖 480 Mbps 下 1–31 口、5 和 10 Gbps 下各 1–15 口，逐口插入 9 类变化，共 549 个变例。31 口双读不覆盖控制环尾部的链接记录。

这些路径目前只在[本地寄存器模拟](../tests/nx729j_usb_hub.cpp)中运行。模拟通过已有的 Wire SMMU 测试建立专用映射，并逐次注入读写失败、拔线和归属丢失。真机仍缺少供电、路由、控制器和受限 DMA 的完整授权与接管，未把测试入口暴露给启动参数。不能据此宣称 macOS 已能使用 Hub、键鼠或 U 盘。

### USB3 参数对照

运行 `python scripts/nx729j-io-wiring.py 目录 --qmp-header drivers/QcomDwc3/QcomQmpUsb3.h` 可复查原机 7 份基础树以及覆盖层。在 [Linux 6.18.66](https://github.com/gregkh/linux/blob/v6.18.66/drivers/phy/qualcomm/phy-qcom-qmp-combo.c#L2817) 源码上运行原有 gen-qmp-usb3-table.py，生成的表与 [UniXNU 7c13943](https://github.com/UniXNU/QcomDwc3/blob/7c13943a757cd5e0234b51e13b159c858de6b57b/QcomQmpUsb3.h) 的内容一致。红魔基础树也包含这 165 组不重复的地址和值，顺序不同。基础树指定高速主时钟 200 MHz，USB 2.0 高速档 66,666,667 Hz。表值一致不代表时钟、方向、复位、供电和实际连接速率已验证。

### QMP 线路交接

新的 [NxQmp.h](../package/NxQmp.h) 对照 Linux 的 [公共复位和选路](https://github.com/gregkh/linux/blob/v6.18.66/drivers/phy/qualcomm/phy-qcom-qmp-combo.c#L3606) 与 [USB3 启动顺序](https://github.com/gregkh/linux/blob/v6.18.66/drivers/phy/qualcomm/phy-qcom-qmp-combo.c#L3798)。按引脚分配决定可用线路，状态上报与授权分离。

| 端口通知 | `qmp_plan` | 可分配的高速通道 | USB 2.0 根端口 |
| --- | --- | --- | --- |
| 仅 USB | usb3 | USB 3.x | 独立 |
| DP D/F | usb3-dp2 | 两条 DP 加一对 USB 3.x 收发线 | 独立 |
| DP C/E | dp4 | 四条 DP，保持 USB 3 PHY 复位 | 独立 |
| 无有效确认或快照过期 | none | 不切换 | 不凭旧角色探测 |

`kern.nxalt` 增加 `qmp_plan`、`usb_data` 和 `qmp_gen`。只有已确认 PAN 通知及此后取得的有效 UCSI 才可产生预期配置。仍需和同次插入的 PM8550B 状态、实际电压、保护状态和硬件所有权核对。USB 3 探测需独立授权，四通道 DP 不允许探测高速对。仅提供视频的适配器不会被当成 USB Hub。

原 DWC3 设备路径固定正插且在 SerDes 参数之前选择 PIPE。红魔副本改为使用本次方向，先写 48 项 SerDes，再启用 PIPE，随后写 TX、RX、PCS，最多等 10 ms 并重读方向。已在主机测试两种方向和三种通道分配。编译前会核对表文件。设备路径仍保留 `bringUp(nullptr)`，无实际资源持有者时不写硬件。此处没有改变 macOS 的设备模式速度，也没有启用旧平板的主机或外屏驱动。

## DP 与 HDMI 扩展坞选模

覆盖层片段 24 和 36 的 DPTX0 位于 0xae90000，像素时钟上限均为 675000 kHz。两份 AUX_CFG0…9 的值与现有 QMP 表一致。硬件路径为 DP Alt Mode，经带转换芯片的扩展坞才是 HDMI 输出。

[红魔的模式选择](../package/NxDpMode.h)在原有 EDID 详细时序之外识别 69 个 CTA 视频编号，参照 [Linux 6.18.66 的 CTA 时序](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/drm_edid.c#L760)。仅采用逐行、可容纳的 RGB 模式。排除只支持 4:2:0 的视频块。对无下游设备的转换器、无有效时序或带宽不足的链路不强制 1080p60。训练候选受接收端上限和端口分配共同约束。USB3 共存时最多用两条通道，降速时重选时序。保留原平板配置的默认回退行为。

### 扩展坞、链路与显示服务

- 按 [Linux 6.18.66 接收端能力和下游接口](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/display/drm_dp_helper.c#L1179)读取 DPCD 基础与可选扩展能力。对转换器仅接受一个下游接收端，限制 RGB8 时钟。EDID 读取最多四块，支持 HDMI Forum 数量覆盖。遇到 I²C DEFER 时重新指定段和偏移。两次核对能力、EDID 与插入事件之后才发布。任何校验失败均撤销本次结果。
- 按 [HDMI Forum 数据块](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/drm_edid.c#L6225)与原 HDMI VSDB 解析 TMDS 限制。超过 340 MHz 需要 SCDC 声明。无 FRL、DSC 或 4:2:0。主机模拟的 165、300、600 MHz 三种组合分别可选 1080p60、4K30、4K60。最后一项还需足够的上游带宽。16 个模式位置饱和时保留 1、2、4 条通道和四档速率能用的最佳时序及低时钟回退。
- [训练测试](../tests/nx729j_dp_training.cpp)抽取 AUX、DPCD 和实际训练函数。参照 Linux 的 [FIFO 序号](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/msm/dp/dp_aux.c#L231)、[应答分类](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/msm/dp/dp_aux.c#L474)、[高通训练阶段](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/msm/dp/dp_ctrl.c#L1413)和 [8b/10b 等待时间](https://github.com/gregkh/linux/blob/v6.18.66/drivers/gpu/drm/display/drm_dp_helper.c#L376)。I²C DEFER 和 DONE 同时置位按拒绝处理。时钟恢复失败、均衡阶段丢失锁定、退出图样失败、接线变化均不会报告训练通过。模拟覆盖 150 组版本、间隔、图样、通道组合，各步骤的失败及拔线，全部 16 个短读位置。没有执行 QMP 硬件写入或实测信号质量。
- [外接屏服务](../package/ShengExternalDisplay.cpp)只发布实际训练带宽内的模式。首次连接和变更分辨率先启动扫描，再更新尺寸与计时属性。就绪位超时先停扫描并关中断。若新时序失败，原链路仍有效时尝试恢复上一个模式，再失败则撤销外屏。拔线及休眠请求会阻止继续使用原有快照。
- 固定的 [ShengUfs 布局](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/SmmuTakeover.h#L204)有 16 个 64 MiB 窗口。内屏直扫使用 0–3，外屏直扫 4–6，临时帧 7，回写 12。外屏限制每帧 32 MiB。拒绝无映射地址、非本槽起点、跨度溢出及失败的接管状态。若撤销映射时 TLB 同步失败，保留相应缓冲并停用该槽至重启。此处理可能暂占内存，防止设备读到已回收页面。

[主机模式测试](../tests/nx729j_dp_modes.cpp)、[切换与扫描测试](../tests/nx729j_dp_display.cpp)和[映射测试](../tests/nx729j_dp_buffers.cpp)分别覆盖解析与限速、驱动函数的连接及切换、内存固定及故障撤销。后两项抽取实际函数，硬件、IOKit 及部分周边函数均用替身。红魔 `dpBootArgLevel()` 仍返回 0，不启用平板 DP 线程、AUX 或外接屏。尚需 PMIC 协商、QMP 共用资源交接、显示 SMMU 接管、AUX 实读、训练和外屏扫描输出验证。

## PM8550B 的 eUSB2 中继

[红魔专用路径](../package/NxEusb2.h)使用 SID 7 的 0xfd00。新版 ROM 的覆盖层第 14 项中，片段 19 引用片段 2。厂商 `repeater-qti-pmic-eusb2.ko` 将 `qcom,param-override-seq` 按值、偏移处理。与 [Linux 6.18.66 的通用配置](https://github.com/gregkh/linux/blob/v6.18.66/drivers/phy/qualcomm/phy-qcom-eusb2-repeater.c#L66-L70)对照如下。

| 偏移 | 含义 | 红魔覆盖 | 通用值 |
| --- | --- | --- | --- |
| 0x51 | USB2 驱动电流 | 0x0a | 0x08 |
| 0x54 | 静噪阈值 | 0x03 | 0x03 |
| 0x57 | 预加重 | 0x04 | 0x05 |

新版手动查询 `sudo sh scripts/nx729j-hardware.sh port` 会在中继已启用且状态正常时复读三项并显示 `tune` 和 `profile`。检测到未知组合时保留原值。不能用这些电气参数判断数据角色。

[DWC3 构建副本](../scripts/nx729j-dwc3.py)在持有独占的 EE0 通道后先验证芯片和归属。冷启动使用红魔值，热接管保留已知调谐，等待 RPTR_OK，再按主机或外设角色设置或清除两处 19.2 MHz 强制位。回读不符时退出。主机模拟覆盖冷启动、热切换、丢写、失去归属和超时。当前日常内核没有授权该控制器接管资源，启动前仍会停止。模拟结果不能证明 xHCI 已工作。

## USB、DP、风扇共享资源

[板级资源核对](../package/NxIoPlan.h)复用 ADSP 的只读 cmd-db 副本。新内核即使使用 `adsp=0` 也可以由 SSH 查询 `sysctl -n kern.nxio_plan`。不启动 DSP、不提交 RPMh 投票、不更改 Wi-Fi 或触摸资源。以下掩码描述表项有效性，不能证明电源已开启或可独占。

* `vrm` 从低位到高位是 L1E、L3E、L15B、L5B、L3F、L16B。USB 要求低五位，DP 模拟电源使用掩码 13（十六进制），风扇另查位 5。全有效为 3f。不同名称若落入同一组电压、使能、模式寄存器，均不能采用。L16B 仍受共享负载限制。
* `mx` 是原机覆盖层 VDD_MXA_LEVEL 的 384 档在 `mx.lvl` 中的索引。`cx` 是 256 档索引。`mmcx` 依次为 RBR、HBR、HBR2、HBR3 在 `mmcx.lvl` 的索引，对照 [SM8550 OPP](https://github.com/gregkh/linux/blob/v6.18.66/arch/arm64/boot/dts/qcom/sm8550.dtsi#L3811-L3830)。负一表示未能匹配，不能把最高档冒充缺失档位。
* `bcm` 按 SN2、SN0、SH1、SH0、MC0、ACV、CN0 排列，全有效为 7f。后续行格式为 `名称@VCD=HS平均/峰值,SS平均/峰值`。这些是按各自单位折算的请求值。VCD 是分组标签。SH1、ACV、CN0 使用掩码，CN0 在活动桶保留双字段。

按 [DWC3 参考请求](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/dwc3/dwc3-qcom.c#L46-L51)，HS 和 SS 内存通路分别为 240/700、1000/2500 MB/s，处理器至 USB 寄存器为 0/40 MB/s。依据 [互连聚合](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/bcm-voter.c#L61-L123)及 [SM8550 节点](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/sm8550.c)，平均值除通道数，峰值不除。模拟验证了其他客户端的平均请求累加、峰值取大、删除 USB 贡献后保留同路径客户端。真实客户端基线仍未知。预览不代表 TCS 可写，也不会改变 ADSP 准入。

### e495789 资源预览

真机 `--hardware io-plan` 读到 `vrm=3b bcm=7f xo=1 mx=7 cx=5 mmcx=1/1/3/4 baseline=unknown applied=0`。六项中仅 L15B 未通过原始表项校验。它也供给 WCN 和 WCD9385，不能据此判断发生断电、修改请求或绕开检查。DP 对应的电源表、四个档位和七组带宽数据均可解析。当前没有同一时刻其他驱动的请求基线。

下一版预览增加 `vrm_check`，从左到右与六个资源的顺序一致。0 表示通过，1 缺条目，2 表损坏，3 路由或对齐错误，4 重复，5 地址别名，6 附加数据过短，7 类型不符。旧版不会返回这个字段，电脑工具保留未确定的状态。

## 已有真机数据

`bd4cf97` 直连电脑时读到 PM8550B `5147/02ae`、`sink=02 sm=39 misc=ab`。CC2 检出 Rp 3 A，手机处于受电角色，检测到 VBUS。Rp 是对端宣告，不能作为实际电流或正在充电的证据。中继 `0b0e/80/80/00/00` 仅表示当时未强制主机时钟。UCSI 无有效快照，保持 `data=unknown`。本机 Linux [完整设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L109-L141) 的 PMIC-GLINK 端口支持双电源和双数据角色，不能按固定外设处理。

## 后续源码

- [Kohala SCPQ](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_typec.c#L61-L104) 与 [Linux 的 CC 识别](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c#L384-L435) 将 Rd/Open 和 Rd/Ra 识别为常规外设端接。只靠 PMIC 的源模式位会误报连接。现在还要求检测到其中一种 Rd 组合且没有冲突的 Rp。空线、音频、调试附件和混合位保留原始端接信息，常规 USB 连接和供电角色均为未知，跳过中继读取。
- [UCSI GET_CONNECTOR_STATUS](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/ucsi/ucsi.h#L333-L355) 的模式 4、5 分别指示 Type-C 1.5 A、3 A。受电时若与实际 Rp 不符，保留供电观测并拒绝推断数据角色。PD 模式仍按伙伴类型处理，允许受电同时作数据主机。
- 当两次 Rp 都为零、MISC 前后均为 `82` 且 SM 仅在 `c2/c3` 之间跳动时，额外标记 `cc_open_hint=1`。原先第 15 次读取即发现变化，没有第二次收尾确认，仍返回 `st=-7`。此前空口和接 Hub 都可能出现该模式，因此仅提示 CC 未见端接，不能断定已拔线、可供电或 VBUS 为零。

CC 解码保留原始七字状态结构。主机测试覆盖 256 种源端状态、256 种受电端状态、双向 SM 变化、PD 角色交换和中继访问边界。尚未在手机上验证新代码。仍需 ADSP 经 PMIC-GLINK 取得有效 UCSI，以及独立验证 xHCI 枚举和 DP 链路。
