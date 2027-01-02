# NX729J 蓝牙适配记录

真机已完成 UART14 描述、固件核验、引脚配置、中断和共享时钟检查。未启动蓝牙，未验证扫描与配对。

## d0eb069 真机结果

46 个固件文件的核验通过，引脚与 IRQ 493 读数和下方历史记录相同。新增的字段为 `cfg=100000 hwcg=1`，同时读到 `votes=000 off=412 pll=1 dfs=0 update=0 source=0`。此时 UART14 的 SE6 分支停止，AP 没有投票。原版将根时钟的硬件控制位误判为未知频率，单独执行 UART 检查也停在 `step=4 err=5 writes=0`。

在 70e0d69 打包后修正了 [TCXO 配置识别](../package/NxUartClock.h)。同一组配置在模拟中报告 `source=19200000`，保留原 `cfg`。这不代表已测得频率，亦不能满足原有 7.3728 MHz 蓝牙启动要求。仍须先做[独立的只读引擎检查](nx729j-qup.md)。此状态不会授权回环或 H4 传输。

## 9def95e 真机结果

```text
bt: state=done transport=2 files=46 check=0 errno=0 radio=untouched pins=stable cfg76=00000001 cfg77=00000001 cfg78=00000003 cfg79=00000001 cfg81=00000001 egpio=00 claimed=00 unknown=00 irq493=60 gcc=stable votes=000 off=412 pll=1 dfs=0 update=0 source=0
```

1. 已使用板级描述，手机 `bluetooth_a` 的 46 个文件全部通过校验。尚无 `/dev/cu.BLTH`。
2. GPIO76–79 的配置是 `1/1/3/1`，四根线都在 GPIO 模式。原厂默认和关机配置为 `0/1/3/1`，其中 CTS 在原厂描述里无偏置，实测为下拉。GPIO81 的 `1` 对应下拉、未开启输出，与原厂休眠的下拉输出低电平配置不同。未读任何电平寄存器，不能确定 BT_EN 实际电平。后续恢复应使用接管前保存的原值。
3. `irq493=60` 表示 Group 1、目标为启动核心，快照未见已注册、使能、挂起、活动或边沿标志。此次只读检查没有保留中断。
4. `votes=000 off=412` 表示 AP 侧未请求列出的分支，SE6、SE0 和共用的从端 AHB 报告停止。剩余分支的停止位为零不能证明独占。保持 UART14、肩键所在的 SE0 以及共享时钟不动，当前条件不允许读取 UART 或发起握手。
5. `9def95e` 的 `source=0` 只表示未匹配两种串口配置。该版本没有记录 `cfg` 和 `hwcg`。

## 硬件依据

- 本机 8f158d3 镜像所带的 19,088 字节 ADT 只有 `/arm-io/wlan`，没有 `/arm-io/bluetooth`。原平板路径在发布地址前要求后者存在，即使放开入口也会失败。
- 红魔主线 Linux 的 `sm8550-nubia-nx729j.dts` 将 WCN7850 蓝牙接到 UART14，最高 3,200,000 波特，BT_EN 为 GPIO81，WLAN_EN 为 GPIO80。SM8550 的 SPI 461 对应 GIC INTID 493。
- 实读 HyperOS4 的 `vendor_boot.img`。7 个 DTB 的 `qcom,qup_uart@898000` 都处于 `ok` 状态，寄存器范围为 0x898000 加 0x4000，中断为 SPI 461 和引脚 79。7 份描述一致。

## 已完成

### 真机用户空间和厂商接线核验

2026-12-29 通过 SSH 对 `bd4cf97` 实测，`--hardware bt-runtime` 返回 `staged=1 marker_match=1 daemon_match=1 running=1 cu_blth=0`。守护程序与标记文件都已出现在系统路径，进程存在。锁定版 [QcaBluetooth 的 macOS 入口](https://github.com/UniXNU/QcaBluetooth/blob/2e10ce0cb3282d24ba511dc3ac11b9d108ec2073/src/qbt_tty.c) 要求 `/dev/cu.BLTH`。该节点缺失，所以暂时不能扫描或配对。这里仅比对文件并检查进程和设备节点，不能据此推断进程内已加载哪些库。即使只读 `kern.qbt_power_on` 也会请求启动，查询工具不访问它。

[原厂接线复核](../scripts/nx729j-io-wiring.py) 同时解析 7 个基础 DTB 和红魔 DTBO14 的引用，不将覆盖应用到固件。结果如下。

| 资源 | 设备配置 | 对驱动的约束 |
| --- | --- | --- |
| 串口 | QUP2 SE6，0x898000，SPI 461，GPIO79 唤醒，字节 0xfd；CTS/RTS/TX/RX 为 GPIO76–79 | 休眠只切 RX 为普通输入，其余三线仍在 SE6。关机和默认状态均回 GPIO。 |
| 另一客户端 | 片段 76 启用 QUP2 SE0 I²C 0x880000，AW9620X 地址 0x12，IRQ GPIO62，L9B | 只看基础树会漏掉该客户端。其 GPI2 DMA 的 SID 为 0x436，与 QUP2 的 0x423 不同。不能对整个 QUP2 复位或撤掉共享时钟。 |
| 使能与控制 | Kiwi 与 CNSS 0x1107 均标注 WLAN_EN 80、BT_EN 81、BT_SW_CTRL 82、WLAN_SW_CTRL 83 | 82 的功能在原厂两处得到印证，未核实运行时所有权，不能套用平板下拉或主动读写其电平。 |
| 共享电源 | L15B、S4E、S4G、S6G | 蓝牙 rfa1 对应无线 rfa2，蓝牙 rfa2 对应无线 rfa1。按 phandle 核对。厂商电压声明、PDC 状态表与当前 AP 请求各有含义，不能用其中之一改写另一项。 |

两棵基础树没有相机 CCI 符号。只对这两条纯相机片段做结构核验，未推断其最终合并状态。驱动侧仍需要独立证明引脚、时钟、IRQ 和 DMA 的实际所有权。

### 固件与板号

1. NX 构建会核对 UART14 基址、INTID 和 WLAN 兼容串。仅当蓝牙节点缺失时使用板级传输描述。已有但格式错误、速率不符或芯片不符的节点继续拒绝。未改写 ADT。
2. 新增管理员按需发起的只读固件预检。沿用两项菜单的现有参数，允许省略 `bluetooth` 或显式设为 0，继续拒绝 `bluetooth=1`。仅在 GPU、Wi-Fi 和 MHI 就绪且 WLAN 独占供电时从 `bluetooth_a` 读取。预检不申请供电、不发布设备、不配置 UART、DMA 或中断。
3. 本地 HyperOS4 的 `bluetooth.img` 通过 1 份补丁、45 个板号文件的长度、TLV 和 SHA-256 核验。主机测试覆盖歧义节点、缺失文件、哈希错误、启动参数互斥、超时和资源收回。固件实际下发仍须以控制器 FC00/19 和 FC00/23 回报为准。

现版要求 `platform-sleep=0`。管理员执行一次 `sudo sysctl kern.nxprobe=10` 发起异步核验。`sysctl -n kern.nxbt` 只读缓存。每次开机最多一次，重复提交不会再次读取 UFS。挂载后的 FAT 读取至多 2,048 次，超过 5 秒即停止发起新读取，已在进行的 UFS 操作仍受下层超时控制。

返回 `state=running` 表示核验中。`state=done` 表示已结束，传输来源 0 表示未确认，1 为已有节点，2 为板级描述。`files=46 check=0 errno=0` 仅表示本机文件核验通过，`check=-1` 表示未进入文件核验。

## UART14 引脚核对

旧的 `kern.rm8` 仅在 `wifi=1` 的引脚观察模式下有数据，配置只保留低 10 位，无法反映 EGPIO 归属。新版本复用 `kern.nxprobe=10` 和 `kern.nxbt`，无需新增启动项。仅在全部 46 份文件验证成功、关闭读取句柄并再次确认 WLAN 状态后，短暂只读映射 GPIO76 配置至 GPIO81 配置。只读 GPIO76、77、78、79 和 81 的 CFG 字，跳过 WLAN_EN 和全部电平寄存器。两遍读取之间有内存屏障，映射释放并发布缓存后线程显式退出。

- `pins=stable` 才会给出五个完整 32 位配置字。顺序为 CTS、RTS、TX、RX、BT_EN。
- 强上拉位 13 置位但低两位不是 3 时，标为 `unknown`。读完固件后再次检查 GPU、Wi-Fi 阶段、PCI ID、MHI 和供电所有权，任一条件不满足即跳过引脚。
- `egpio`、`claimed` 和 `unknown` 是十六进制掩码，位 0 至 4 依次对应上述五个引脚。位 11 置位且位 12 清零记为外部 EGPIO，两位均置位记为 TLMM 已接管。仅位 12 置位或出现未知高位记为未知。两位均清零不推断共享归属。
- `pins=changed` 表示前后不同、采样期间失去前提条件或最终复核失败，`invalid` 表示有全 1 读数，`unmapped` 表示映射不可用，`skipped` 表示前提未满足。这些状态均不发布引脚配置。

主机模拟覆盖映射和线程资源释放、只读范围、全部五个引脚的高位变化、失败后不读取以及缓存不重复采样。下一版在各次双读之间复查无线状态，并在 GCC 检查成功后复核五个引脚。任一引脚配置不再一致或复核失败，都撤下这组引脚、中断和时钟快照。后续要先确认引脚归属、QUP2 共享 DMA 和 IRQ 的占用及恢复策略，并解决 WLAN 与 ADSP 供电交接，再实测控制器回应。

## UART14 中断核对

同一条核验结果包含 `irq493`。仅在固件全部通过、TLMM 配置稳定和无线仍就绪时，使用 ArmCpu 已映射的 GICD 复核两次。未查询或不可靠时为 `na`。可见时用两位十六进制记录，从位 0 到位 6 分别表示已注册、已使能、挂起、活动、边沿、Group 1、目标为启动核心。即使读出 `60` 也不代表所有权已获得。不会清 pending、申请 ISR 或更改目标。读取函数无法申请、使能 ADSP 中断，ADSP 也不能申请 UART14。注册表须为尚未申请的三条 ADSP 中断和 UART14 留出空间。

已把平板的 SMMU 直通设置和 TLMM 汇总中断注册从 NX 路径排除。真机仅核对了只读路径，未变更手机上的中断状态。

## UART14 时钟核对

同一次核验最后执行[时钟检查](../package/NxUartClock.h)。需要全部引脚配置稳定，无外部 EGPIO 或未知位，且 INTID 493 位于 Group 1、未注册、未启用、未挂起、未活动。程序只读 GCC 的三个窗口，基址为 0x100000，偏移分别为 0x1e000、0x23000、0x52000。两次按相反顺序读取 14 个白名单字段，中间执行屏障。释放映射前再次核对中断和无线状态。不访问 UART、FIFO、其他用户的电平或 DMA，不切换时钟。

电脑端使用 `scripts/nx729j-live.py` 原有连接参数加 `--hardware bt` 仅查看 `kern.nxbt` 的缓存。该命令不会发起预检。检查系统当前的守护进程和串口节点仍用 `--hardware bt-runtime`。

| 字段 | 解读 |
| --- | --- |
| `gcc` | 仅 `stable` 发布下列数据。未满足条件、映射失败、全 1 或前后不一致分别为 skipped、unmapped、invalid、changed |
| `votes`、`off` | 低 4 位依次为共享 core、slave AHB、master AHB、core 2x。位 4 为左肩键 I²C 的 SE0，位 10 为 UART14 的 SE6。votes 记录 GCC 请求，off 记录各 CBCR 的位 31 |
| `pll` | GPLL0 请求位。无法据此确定是否已锁定 |
| `dfs`、`update` | 自动调频或正在更新。任意一个置位时不推断源频率 |
| `source` | 按 Linux 的 GPLL0 EVEN 配置和 M/N/D 字段辨认 7,372,800 或 51,200,000 Hz。新格式还识别 19,200,000 Hz TCXO 旁路。均为标称配置，0 表示未识别 |
| `cfg` | 新格式。SE6 的 GCC 0x1e764 寄存器与 0x10371f 做按位与，保留 HID、时钟源、模式及硬件控制位。000001 对应 TCXO、除 1、无 M/N，忽略遗留分数寄存器。002601 还须校验 M/N/D 比率 |
| `hwcg` | 新格式。0 至 3，位 0 来自从端 AHB 的 0x233d0 位 1，位 1 来自主端 AHB 的 0x233cc 位 1。自动门控使能时，停止位可能反映分支空闲，不能用门控位替代停止位或 AP 请求 |

对应 [SM8550 GCC](https://github.com/gregkh/linux/blob/v6.18.66/drivers/clk/qcom/gcc-sm8550.c#L952-L987) 的 SE6 两种配置，M/N 分别为 384/15625 和 64/375。前者对应 115200 × 16 × 4，后者对应 3200000 × 16。主机测试核对了时钟字段变化、映射失败、错误 IRQ、无线状态丢失及输出截断。即使读到目标配置，仍缺 UART 的独占授权、实际波特率与控制器回应。

## 初始版本握手

[FIFO 版本查询](../package/NxBtFifo.h)是独立实现，只列入主机验证清单。没有给它接入内核寄存器窗口或用户命令。`BluetoothProbe.cpp` 仍拒绝启用旧平板的 DMA 和供电路径。必须先由板级资源管理者独占 UART14、保持无线电和时钟、确认串口中断已保留并屏蔽、证明 DMA 不在使用。仅有上述只读缓存不能满足条件。

采用 [Linux 串口 FIFO](https://github.com/gregkh/linux/blob/v6.18.66/drivers/tty/serial/qcom_geni_serial.c#L758-L832)、[GENI 定义](https://github.com/gregkh/linux/blob/v6.18.66/include/linux/soc/qcom/geni-se.h#L78-L300)和 [btqca 版本响应](https://github.com/gregkh/linux/blob/v6.18.66/drivers/bluetooth/btqca.c#L16-L89)。

1. 核对 SE6 的 UART 协议、FIFO 可用性、QUP 版本、收发深度、115200 8N1、CTS、自动 RFR、时钟、四字节小端打包。两次确认收发引擎和缓冲为空，无遗留中断。没有复位或清空其他客户端数据。
2. 先启动接收，再以长度 5 发送唯一的 H4 命令 `01 00 fc 01 19`。收齐长度为 21 的 Command Complete，检查尾部静默和发送完成。等待预算 250 毫秒，撤销阶段另限 10 毫秒。每轮也限制轮询次数。
3. 只取消自己发起的命令，核对取消回执、剩余字数和状态恢复。失去所有权立即停止访问。不能确认已经收尾时标记需要资源管理者介入，不公布版本，不重试。不会操作时钟、BT_EN、SW_CTRL、GSI、DMA 指针或共享复位。
4. 原有版本解析器与补丁选择器共同验证 product 0x19、SoC 0x40170200 和 ROM 0x0200。握手不读取或下发文件，不查板号，也不进入 3.2 Mbaud。FC00/23 须等到后续补丁实际加载后执行。

[内存测试](../tests/nx729j_bt_fifo.inc)覆盖 20 处分包边界和整包、接收长度 0 至 24、逐字节修改、逐次撤销权限和总线故障、超时和清理失败。主机测试通过。当前没有手机端的 FC00/19 回应，蓝牙扫描、配对和音频仍待适配。

## WCN7850 引导联测

在电脑上用 [QcaBluetooth 2e10ce0](https://github.com/UniXNU/QcaBluetooth/tree/2e10ce0cb3282d24ba511dc3ac11b9d108ec2073) 和其 [Linux 锁定文件](https://github.com/ianchb/sm8550-mainline/blob/1fb56e66091e71160d7c7f8e13b065d5b6ab8b8c/drivers/bluetooth/btqca.c) 运行完整引导。UART 和控制器使用[内存模拟](../tests/nx729j_bt_stack.cpp)。FAT、文件校验、板级回调、H4 重组、IBS、Linux 选择逻辑和分段下载均使用实际代码。源镜像为只读，改动仅在传输副本中。

联测复现了一个兼容问题。Linux 的板号读取只检查最小长度，6 字节的异常回包也能通过，读取失败仍可能尝试通用文件。[红魔命令检查](../package/NxBtCommand.c)限制版本为 15 字节，校验 product、SoC、ROM 后才允许切速，板号回包必须恰好 5 字节并有对应的 A17 配置。未识别、超时和异常包都终止会话。构建脚本只在 NX 的 qbt_linux.c 引用处引入检查，保留原库和 Linux 源码。

测试遍历 45 个合法板号、17 种分包、15 类故障、3 个未知板号和两处摘要读取失败。逐段检查 220428 字节补丁，验证 NVM 副本只按预期调整标签 17 和 27。模拟空闲后再次收发 HCI 命令并关闭。红魔没有平板的接收唤醒处理器，因此空闲时不写 GPIO79 唤醒寄存器、不关串口时钟，保留带内休眠。停用平台休眠入口。真正的睡眠与唤醒电流仍待实测。

上述测试使用本地 `NX729J_BT_IMAGE` 和备好 `out/linux` 的 `QCA_BLUETOOTH_DIR`，运行 [test_nx729j_bt_stack.py](../tests/test_nx729j_bt_stack.py)。[启动路径](../package/BluetoothProbe.cpp)的红魔资源入口仍拒绝平板 DMA。未确认独占的 SE6、中断、供电和硬件版本前，不能认为实机已经接通 HCI、完成扫描或配对。
