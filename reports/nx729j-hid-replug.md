# NX729J 整坞重插与同次开机继续输入

## 适用范围

新内核加入独立的 USB 2 键鼠恢复入口。适用于已经停机的本机 USB 2 主机，
包括纯数据受电 Hub、无源 Hub、只有 USB 2 数据的坞，以及带有效 Pin C/D
通知的一线通。首次仍用原有的键鼠命令。短测成功后可以在同次开机转入持续输入。
持续输入期间整坞拔掉，重新接好后可重新核对端口并申请恢复。

本轮在控制器和板级模型通过。当前手机仍运行 fbbecf0，没有上述恢复入口。
目前需手动发起恢复。键鼠从仍接着的 Hub 上单独拔换，沿用原有热插拔处理。
外屏桌面、USB 3、外部端口开关和电脑直连串口仍独占一次开机。

## 操作与判据

- 同一 root 管理的目录放置 [nx729j-replug.sh](../scripts/nx729j-replug.sh)、
  [nx729j-host.sh](../scripts/nx729j-host.sh) 和
  [nx729j-hid-watch.inc](../scripts/nx729j-hid-watch.inc)。
  仅连接测试键鼠，保持 Wi-Fi、供电类型与接法不变。
- 先运行 `sh nx729j-replug.sh status`。parked 表示上次枚举结束且已停机，
  disconnected 表示运行中断，需要进一步核对连接变更。只有 eligible=1 可重新检查。
  较长时间不动的显示器可能没有新通知，此时不复用过期的显示授权。
- 管理员运行 `sh nx729j-replug.sh check` 时取得一次新的 UCSI 与 USBIN 读数，
  核对角色、供电、时钟、停机、DMA 所有权和寄存器。不会启动控制器。
- 管理员运行 `sh nx729j-replug.sh start` 时重新做完整检查并取第二组新读数。
  只向本次确认过的 xHC 发送一次 HCRST。收回相同映射下的旧队列并验证空队列后，
  才能按新一轮的实际设备描述符启动输入。两轮状态续期且至少有一个键鼠端点
  已启用才输出成功行。移动鼠标或敲击测试键后，再核对对应报告计数和实际反应。
- 要结束当前键鼠会话时，用管理员权限执行 `sysctl -w kern.nxhid_keep=0`，
  再查看状态和按键释放情况。保留供电和 USB 角色，不自动切换到电脑设备模式。
  如果显示 retained 或控制器没有停机回执，保留原有隔离内存，禁止再次启动。

## 控制器与测试证据

[板级线程](../package/NxHostReplug.inc) 持续复用同一个 Machine。
上一轮为正常结束时，要求控制器已停、所有配置已释放且没有输入错误。
若使用中拔线，必须同时出现根端口连接变化、UCSI 已确认的新通知和新的有效供电对。
传输故障、异常中断、温度或权限异常不能单独作为重新接入的证据。

[复位实现](../package/NxXhciReplug.h) 参考 Linux 6.18.66 的
[主机控制器复位](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/host/xhci.c#L188-L239)。
核对 HCHalted、IMAN、DCBAAP、CRCR、ERST 和 ERDP，拒绝地址漂移和过流信号。
HCRST 后先等复位位清除，再等 USBSTS.CNR 清除，最多 200 ms。
对比硬件能力、空队列和原来的 SMMU 表。只有软件代次前移。SID、ASID、VMID、
页表和 128 KiB DMA 窗口保持不变，旧令牌失效。此流程不写 VBUS、调压器或 PHY。

- [控制器模型](../tests/nx729j_usb_replug.cpp) 在每个读数与授权点注入一次丢失，
  覆盖超时、寄存器残留、错误环地址、能力变化和时钟回退。
- [板级模型](../tests/nx729j_replug_wire.h) 执行真实入口与键鼠队列，覆盖前后两次
  重启接管、32/64 字节上下文、翻转、整坞断开、端口变更缺失、PD 合约变化、
  过流、过热、复位失败和映射异常。成功路径始终只分配一次，SMMU 写入保持 16 次。
- [服务模型](../tests/nx729j_staged_link.cpp) 与
  [脚本模型](../tests/test_nx729j_replug_tool.py) 分别验证续期所有权和命令次序。
  上机仍需确认 HCRST 后的寄存器、真实键鼠上报、重插及 Wi-Fi / SSH 连续性。
