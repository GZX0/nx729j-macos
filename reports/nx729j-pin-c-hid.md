# 红魔 8 Pro 一线通显示器和键鼠联调记录

## 手机实际状态

手机仍运行 `fbbecf0`。没有重新刷机、重启、重置 USB 控制器或切换供电。接入的是能供电且带键鼠的一线通显示器。

| 检查 | 本次结果 |
| --- | --- |
| 控制链路 | 已从 SSH 读取 ADSP 与端口缓存。UCSI 1.1 已确认 6/6，显示通知已确认 10/10 |
| 最近一次匹配的接线 | UCSI 第 9 代为 `406b0000`，手机为数据主机和电源受电端。CC1 与 GPIO11 一致。该次 GET 已过期 |
| 显示信号 | 第 9 条曾为 HPD 高，后被连接器变更撤回。第 10 条为 Pin C、HPD 低、IRQ 低，已过期，不能推断当前电平 |
| 设备树和控制器 | IOUSBHostController、IOUSBHostDevice、USB HID 均为 0。主机状态 idle，控制器写入 0 次 |
| 满电状态 | 100% 时电池电流有 0、−22 和 −26 mA 记录，状态仍为充电。该读数不能用作下游设备的供电预算 |

[此前的翻转记录](nx729j-usbc-display-fbbecf0.md)中出现过 4.652 V 和 4.797 V 的 USB 输入。前者低于键鼠试验的 4.75 V 下限。仅凭这两次数据无法确定压降原因。

## 本地代码可验证到哪一步

在 Pin C 分配下，四条高速通道留给 DP。USB 2.0 键鼠可以使用独立的 D+/D− 线对。没有申请 USB 3、视频输出、VBUS、共享电源或 AUX 的控制权。短测仅适用于有独立供电的 USB 2.0 高速 Hub 及其下游 Boot 键鼠。

| 阶段 | 实现及边界 |
| --- | --- |
| 新显示通知 | [监听脚本](../scripts/nx729j-display-window.sh)以启动时通知为基线，限时等待新到且已确认的 Pin C、HPD 高、无 IRQ 的通知，再做一次 UCSI 查询。发现满电状态和电流方向矛盾时只等待另一份完整的新样本。查询后的变更直接结束本轮 |
| 被动观测 | 已有的 `nxscreen_audit_start` 可以在显示信号失效时检查资源。`audit=observed` 不能启动键鼠 |
| 两次独立测量 | [试验脚本](../scripts/nx729j-display-hid.sh)先获取一次 UCSI 和 USB 输入读数，向 `nxscreen_hid_check` 提交只读检查。仅 `audit=checked` 允许继续。再获取一组连续的新代次，核对输入电压、方向、事件、合同和连接器确认记录 |
| 主机接管 | [内核入口](../package/NxHostStart.cpp)只接受单独的 `nxscreen_hid_start`。排队前拒绝过期的首个样本，避免占用本次开机唯一的 HID 试验机会。内核再次检查 PMIC、GPIO11、触控供电、温度、电量、时钟、DMA 隔离和显示驱动空闲状态 |
| 键鼠 | USB 2.0 轮询窗口上限 800 ms。遇到失效或断开时撤销输入并尝试停机。无法证明安全停机的 DMA 资源保持占用。只报告接口和事件计数，不记录按键内容 |

Linux 6.18.66 的 `drivers/soc/qcom/pmic_glink_altmode.c` 在服务上线时请求订阅。UCSI 的 `GET_CONNECTOR_STATUS` 不会产生新的 DP 通知。本次没有重复订阅、回放旧通知或延长有效期。

## 下一次上机

需加载包含上述入口的合并内核，保持只生成一份 GPU 横屏镜像。部署时将对应版本的 `nx729j-host.sh`、`nx729j-display-window.sh`、`nx729j-display-hid.sh` 和 `nx729j-thermal-guard.sh` 放在同一受信任目录，由 root 持有且组和其他人不可写。优先通过 SSH 在手机端执行，避免跨网往返消耗有效时间。

1. 先确认电量和网络自启正常，确认 ADSP、GLINK、PAN 和 UCSI 已运行。先读取热状态，确认屏幕点亮，接口干燥且无过流告警。
2. 有新的插入事件时先完成连接器变化确认。监听新 HPD 时使用 `sh nx729j-display-window.sh watch`。返回 `display_window=ready` 仅表明当时的信号和端口吻合。
3. 在受控测试时明确执行 `sh nx729j-display-hid.sh test-pin-c`。这会在条件全部满足时配置 USB 2.0 PHY、DWC3、专用 DMA 和 xHCI。测试有系统卡住或重启的风险，不得放入开机任务。
4. 根据 `kern.nxhost`、`kern.nxhost_audit` 和 `kern.nxhid_diag` 区分供电、时钟、PHY、枚举和输入失败。即使发现 Hub，仍需分别核对键鼠报告和实际输入。`host=hub` 不能证明常驻使用。

## 验证范围

两种方向的控制器模型均已走通 480 Mb/s 的 Hub、键盘、鼠标、事件交付和停机。另验证了变更 PD 合同、翻转、过期、失去 HPD、中断、未确认通知和低电压等拒绝路径。模拟速度不代表手机实际协商速度。ARM64 目标文件核对了 6 个调用入口的选择参数，没有生成新系统内核。

[复合接收器](nx729j-usb2-composite-receiver.md) · [DP 开关与 AUX](nx729j-dp-inputs.md) · [温度、风扇和运行期只读观测](nx729j-thermal-guard.md) · [触控双指兼容模式](nx729j-scroll.md)
