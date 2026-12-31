# NX729J 带电 Hub 验收顺序

本轮使用 [2aaa477](https://github.com/GZX0/nx729j-macos/tree/2aaa47742ad32e858b126765edd56b5f70e5b765) 的 [构建 52928820891](https://github.com/GZX0/nx729j-macos/actions/runs/52928820891)。[上一次实测](nx729j-online-2c4d9ee.md)来自 2c4d9ee。[本次实测](nx729j-online-2aaa477.md)确认手机的主机角色及显示器热插拔，未启动 xHCI。

## 本轮能回答的问题

| 验收项 | 通过条件 | 仍需单独验证 |
| --- | --- | --- |
| 连接器变更 | CCI 确认本端口的变化，确认数与指示数相符，新一次状态读取的低 16 位清零 | 不同接线和再次插拔能否稳定切换 |
| USB 2.0 主机 | 独立控制器完成地址分配，读出设备和配置描述符，确认高速 Hub 后停机 | Hub 的配置、系统常驻枚举和下游端口、键鼠 |
| 外接显示 | 对照接空坞和接 HDMI 后的模式通知、方向、SVID、引脚分配、HPD 与 IRQ | USB 3 的 QMP / PIPE、DP 的 AUX、EDID、链路训练和实际出图 |

内核保留 `usb=0` 关闭旧平板的启动路径。[独立主机入口](../package/NxHostStart.cpp)只由管理员在分阶段调试模式中触发。此次没有自动切换角色、改共享电源电压、驱动 VBUS 或配置外部 Hub。供电数值只说明手机当时的输入，不能作为开启下游端口的依据。

## 电池启动与端口测试分开

[电量助手](nx729j-battery-boot-2aaa477.md)可独立运行。若已看到 `live` 或 `already-live`，核验当前 ADSP、GLINK、PMIC 和发布状态后跳过下面的硬件启动步骤。不要重复申请中断、写入启动请求或补做只允许在交接前执行的电源检查。

完成端口注册和模式订阅后，可在带电空坞上单独执行 `sudo sh nx729j-host.sh sample-input`。它只申请一次端口 GET 和一次 USB 输入 GET，要求同一连接器状态和连续的采样代次，核对通知、确认数及先后顺序后退出。没有主机请求。2aaa477 会报告 `pd_cache=unavailable`，不影响已有输入测量。新内核的 `kern.nxpd_contract` 只显示已确认且未过期的状态、RDO、BC 及注册能力，不能仅凭 RDO 推算电压。主机入口的 4.50–5.50 V 限制不变。

模拟环境已覆盖普通 USB 和 DP Pin D 空坞下从主机请求到读完 Hub 描述符、禁用槽位与停机的完整流程。两者均得到 7 次完成、480 Mb/s 和配置号 3。配置前后不一致，或全部读取后 HPD 升高时，驱动丢弃结果并停止。以上数字来自模拟设备。真机仍待验证。

## 每次开机的顺序

1. 核对写入收据、镜像摘要、设备指纹与新的开机时间。先直连电脑，保持屏幕亮、Wi-Fi 和 SSH 正常。电源检查在 IPCC 接管前完成。确认没有潮湿、过流、异常发热或线缆损伤。端口状态的单个高位无法独立判断潮湿，存在警告时停止。
2. 逐段确认 IPCC、PDC6、SPI 和看门狗。使用 [ADSP 启动工具](../scripts/nx729j-adsp-online.sh) 的 adaptive 请求。确认载入记录显示 `gate=pass post=63 delta=0` 后才启动 GLINK。每步只提交一次，遇到超时或 SSH 中断只查缓存。
3. 等电池读数完整，用 [端口工具](../scripts/nx729j-usb-role.sh) 的 staged-notify 执行首次通知与查询。若角色判断失败，检查 `kern.nxucsi_events` 的 basic、CCI 和读取次数。先前的 5a44 表示状态中仍有变化位，不能抹掉这些位或重复首次请求。基础回执确认后用 [PAN 工具](../scripts/nx729j-pan.sh) 单独订阅。
4. 给空 Hub 接上匹配的 PD 电源，确认手机接口干燥，换接 Hub。暂不接显示器、USB 外设和电脑。等电池重新报告受电，再用 [连接器工具](../scripts/nx729j-ucsi-register.sh) 的 staged-register 读取能力、启用通知、按 CCI 确认本端口变化。回执中须有 `ports=1 enabled=1`，指示、确认数相等。未收到回执时只读原始事件、PAN 和端口缓存。
5. 再等一次完整电池刷新。仅在 PAN 正常监听、无模式事件、CC 与方向引脚一致、端口无故障、供电和中继器检查通过时，运行 [主机工具](../scripts/nx729j-host.sh) 的 staged-hub。它先读新一代连接器状态，再读取同一次接线的 4.50–5.50 V 输入，最后提交该代次。保持线缆不动，不启动其他硬件命令。
6. 核对 `kern.nxhost`。须同时得到 `host=hub`、`step=hub`、`result=15`、`halted=1`、`mbps=480` 和非零配置编号。480 Mb/s 表示协商的 USB 总线速度，实际文件吞吐量另测。该编号来自配置描述符，未发 SET_CONFIGURATION。macOS 的设备列表仍可能为空。

## 失败与后续

- 记录 `kern.nxucsi_events`、`kern.nxucsi`、`kern.nxpan_rx`、`kern.nxpan`、`kern.nxalt`、`kern.nxbat`、`kern.nxusbinput` 和 `kern.nxhost`。区分未收到通知、只有其他端口或旧格式消息、收到本端口事件但未能确认。没有显示通知时不分配高速通道。
- 若卡在 rails，先查具体电源页、错误码、调节器类型和重复测量。旧版 S6G 读数不一致，L15B 资源归属仍需核对。不得强制投票或绕开检查。
- 若已发布 DMA 映射、状态为 retained 或控制器停止未确认，保留映射，本次开机不再提交主机请求。独立的 128 KiB 映射无法涵盖系统 xHCI 驱动日后自行申请的内存。
- 仅在主机工作线程结束且确认停机、没有未决硬件错误时，才另做 HDMI 插拔观察。先记录无 HDMI 的基线，再接显示器核对通知。即便有 HPD，也需完成链路训练后从外屏确认图像。
- 后续常驻 Hub 还要接入受限动态 DMA、控制器中断、IOKit 发布和拔出回收。USB 3、无源 OTG、串口和有线网分别验收。
