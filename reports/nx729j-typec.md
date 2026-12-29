# NX729J 的 USB-C 角色识别

## Hub 和外接屏

新一轮 SSH 对照仍为电脑直连 CC2 受电，`ucsi=offline`、`alt=offline port=0 events=0`。IORegistry 未发现 AppleUSBXHCI 和 IOUSBHostDevice。此前接无外部供电 Hub 未获得稳定的 CC 结果。尚未确认手机对外供电，也未验证 USB 外设枚举或 DP 图像。

红魔同机 [Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L109-L141)在 PMIC GLINK 下定义双电源和双数据角色，方向输入为 TLMM 11。USB2 接 DWC3 和 PM8550B 中继，USB3 与 DP 共用 QMP PHY。端口角色协商、USB 主机枚举和 DP 链路训练需要分别验证。

新版 HyperOS4 的 7 个基础树均有 `i2c@988000/fsa4480@42`。DTBO 第 14 项的 `__fixups__.fsa4480` 指向片段 24、36 的 DP AUX 切换器，`__fixups__.tlmm` 另指向片段 61 的 `nubia,usb_switch_dp`。该节点指定 GPIO90 为使能，GPIO91 为模式。GPIO90 在平板的音频驱动上用作功放复位。两机虽有相同的 FSA4480 地址，外部控制线路不能照搬。

待编译的 [dpsw](../package/NxDpSwitch.h) 由 `sudo sh scripts/nx729j-hardware.sh dpsw` 触发，普通用户可读 `kern.nxdpsw`。对 GPIO11、90、91 正反向复读。只有方向和归属均符合时才读 GPIO11 输入和 GPIO90/91 输出锁存位。复用为 PHY 等功能时显示 na，插拔期间读数有变化时丢弃整组。不会拉高使能、配置开关、开启 VBUS 或启动 PHY。

[DP 通知解析](../package/NxAltMode.h)对端口 0 分开记录断开、HPD 低、DP、过期和无效。检查方向、SVID、引脚分配和 IRQ，撤销不可靠的旧 HPD。C/E 与 D/F 分别对应四通道和双通道分配，仅代表收到的通知。未向 PMIC 订阅新事件，也未读取 EDID、执行链路训练或输出视频。下一轮应依次核对 UCSI、插拔与供电、xHCI、Hub 设备和 DP Alt Mode，再验证 AUX 及 EDID。

## 已有真机数据

`bd4cf97` 直连电脑时读到 PM8550B `5147/02ae`、`sink=02 sm=39 misc=ab`。CC2 检出 Rp 3 A，手机处于受电角色，检测到 VBUS。Rp 是对端宣告，不能作为实际电流或正在充电的证据。中继 `0b0e/80/80/00/00` 仅表示当时未强制主机时钟。UCSI 无有效快照，保持 `data=unknown`。本机 Linux [完整设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L109-L141) 的 PMIC-GLINK 端口支持双电源和双数据角色，不能按固定外设处理。

## 后续源码

- [Kohala SCPQ](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_typec.c#L61-L104) 与 [Linux 的 CC 识别](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c#L384-L435) 将 Rd/Open 和 Rd/Ra 识别为常规外设端接。只靠 PMIC 的源模式位会误报连接。现在还要求检测到其中一种 Rd 组合且没有冲突的 Rp。空线、音频、调试附件和混合位保留原始端接信息，常规 USB 连接和供电角色均为未知，跳过中继读取。
- [UCSI GET_CONNECTOR_STATUS](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/ucsi/ucsi.h#L333-L355) 的模式 4、5 分别指示 Type-C 1.5 A、3 A。受电时若与实际 Rp 不符，保留供电观测并拒绝推断数据角色。PD 模式仍按伙伴类型处理，允许受电同时作数据主机。
- 当两次 Rp 都为零、MISC 前后均为 `82` 且 SM 仅在 `c2/c3` 之间跳动时，额外标记 `cc_open_hint=1`。原先第 15 次读取即发现变化，没有第二次收尾确认，仍返回 `st=-7`。此前空口和接 Hub 都可能出现该模式，因此仅提示 CC 未见端接，不能断定已拔线、可供电或 VBUS 为零。

只修改手动查询时的解码及文本输出。保留原始七字状态结构，未增加寄存器地址、读取次数、硬件写入或启动选项。主机测试覆盖 256 种源端状态、256 种受电端状态、双向 SM 变化、PD 角色交换和中继访问边界。尚未在手机上验证新代码。仍需 ADSP 经 PMIC-GLINK 取得有效 UCSI，以及独立验证 xHCI 枚举和 DP 链路。
