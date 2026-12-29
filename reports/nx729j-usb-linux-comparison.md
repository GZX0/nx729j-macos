# NX729J USB 失败路径与 Linux 对照

> 这里记录早期 Linux PE 和 macOS USB 串口测试。后续 Wi-Fi 和 SSH 已通过真机验证。当前目标是 Hub 和外接显示器，采用完整设备树和红魔量产机的参数，见 [USB-C 进度](nx729j-typec.md)。不要依照下文把端口固定为外设。

## 结论

最近的 `macOS - USB serial` 黑屏且没有枚举，根因已经从“VBUS 判据过严”缩小到 USB 控制器接管顺序。Type-C 采样 `port st=2 model=5147 kind=2ae own=2 sink=2 sm=19 misc=a9` 能证明被动连接已经去抖并检测到 VBUS。放宽这个判据后，代码仍然在接管 DWC3 时停止，说明失败发生在控制器、HS PHY 或 eUSB2 repeater 初始化阶段。

## Linux 主线的安全启动顺序

`KFCheems/nx729j-mainline-linux` 固定提交 `fcd37871e01c5fca37d1fb2859a54469647ed132` 的最小设备树采用以下策略

1. 删除 `usb-role-switch`，设置 `dr_mode = "peripheral"` 和 `maximum-speed = "high-speed"`
2. 给 `usb_1_hsphy` 接上 `pm8550b_eusb2_repeater`
3. 给 repeater 提供 `vdd18 = L15B_1p8` 和 `vdd3 = L5B_3p1`
4. 由 Linux 的 GCC、reset、interconnect、HS PHY、repeater 和 DWC3 驱动按顺序完成初始化
5. UDC 出现后才创建 ACM/ECM/RNDIS gadget

Linux 的 eUSB2 device mode 会先启用两个 repeater regulator，写入 `0x46=0x80`、调谐 `0x51=08`、`0x54=03`、`0x57=05`，等待状态寄存器 `0x08` 的 ready 位，然后清除 host force 的 `0xe8` 与 `0xed`。当前 XNU 只继承固件的寄存器快照，没有执行这套 repeater、HS PHY、GDSC、reset 或 interconnect 流程。

Linux 的 VBUS override 写入顺序是 SuperSpeed QSCRATCH 的 lane-present，再写 HS QSCRATCH 的 `UTMI_OTG_VBUS_VALID | SW_SESSVLD_SEL`。当前 `DualSession` 反过来先写 HS `0x810`，再写 SS `0x830`。这与 Linux 不一致，已列为后续实验项，但在补齐 PHY/repeater 前不应继续刷双 PHY 镜像。

## 当前 XNU 与 Linux 的差距

| 阶段 | Linux 主线 | 当前 XNU |
| --- | --- | --- |
| 角色 | 固定 peripheral 或 PMIC-GLINK role switch | 继承启动器状态 |
| HS PHY | `phy-qcom-eusb2` 初始化、复位、时钟和 POR | 只读 GCC/核心状态 |
| eUSB2 repeater | PM8550B regulator、调谐、device mode、ready poll | 未映射 SPMI repeater 页 |
| DWC3 | reset、clock、ICC、UTMI select、PHY 后 probe | 直接进入自定义 SMMU/DualSession |
| SS | 最小 PE 关闭 SS handoff | macOS ACM 入口强制 `WireDual` |
| gadget | UDC 出现后再绑定 ACM/ECM | 先接管控制器再发布节点 |

## 调试策略

已在 Linux PE 中加入一次性 USB 网卡诊断通道。它保留 ACM，同时创建 RNDIS 和 ECM，设备地址固定为 `172.16.42.1/24`，TCP 端口 `2222` 只接受 `status`、`window`、`messages`、`slots`、`wcn`、`touch`、`fastboot` 等只读命令。这样可以在 Linux 成功启动后从 Windows 读取日志，不需要重复编译 macOS 内核。Windows 优先使用 RNDIS 网卡，Linux 主机可使用 ECM。

真机结果需要单独记录：PE Actions `52084630906` 的镜像只写入 `boot_a` 后，手机没有画面，Windows 也没有出现 RNDIS、ECM 或 ACM 设备。手机仍可手动回到 fastboot，随后已恢复原来可进入 macOS 的 `boot_a`。这说明 Linux PE 在此机上同样没有完成 UDC/eUSB2 链路，不能把“Linux PE 能启动”当作 USB 硬件已经工作，也不能直接提供 SSH。

## 后续实现顺序

1. 先验证 Linux PE 的 UDC、RNDIS/ECM 和固定地址，建立稳定日志链路
2. 在 XNU 中做只读 preflight，读取 DWC3、HS PHY、QSCRATCH、Type-C 和 repeater 状态，禁止 SMMU、PHY 写入和 RUN_STOP
3. 只有 preflight 显示 HS PHY/repeater 已由固件正确交接时，才实现 HS-only peripheral。该模式固定 peripheral，跳过 SS scratch，不改变 PMIC 电源
4. 最后才评估 Linux 顺序的 repeater/PHY bring-up 和 SS→HS QSCRATCH 顺序

Wi-Fi 仍需单独处理。主线的 WCN7850 pwrseq 需要七路 regulator，NX729J 设备树当前只明确给出六路，不能把 Wi-Fi 和 USB 放进同一轮实验。
