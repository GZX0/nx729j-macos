# USB 3 只读文件核验

当前手机运行 fbbecf0，没有这项接口。下表是开发机结果，真机协商、文件传输和系统枚举均待测。

| 验证层 | 本地结果 |
| --- | --- |
| FAT16、FAT32 | 用独立的 PyFatFS 制作 16、64 MiB 的 FAT16 和 64、128、260 MiB 的 FAT32 临时镜像。五份均读回 65,536 字节，逐字节一致。另有分区表、不同簇大小、镜像 FAT 不一致、伪造长度、换盘和内容损坏测试。 |
| SCSI 与 USB 批量传输 | 模拟设备逐字节检查命令、方向和传输长度，21 条命令逐个中断，逐一改动返回的 13 个状态字节，全部拒绝。 |
| 板级工作线程 | 接入生产线程的独立 xHCI 模型实测了 5→5、10→10 和 10→5 Gb/s 三种组合。典型单分区流程 142 个完成事件，17 组命令与回执，14 次 READ(10)。完成后两个设备槽均释放，控制器停机。 |
| 重叠和故障 | 覆盖两种上下文尺寸、正反插、热启动和冷启动。错误插口、过流、重插、短读、过期事件、错误端点、SSP 编号错配、错标签、PHY 失锁和退出未确认均不得报通过。 |

## 验证步骤

1. 在电脑本地临时目录运行 `python scripts/nx729j-marker.py 目录`。只生成一次 `NX729J.BIN`，拒绝覆盖。内容长度 65,536，CRC32 为 `d4b4e0cc`。用普通文件复制将其放到专用测试 U 盘根目录，`python scripts/nx729j-marker.py --check 盘符根目录` 可再比对一次。正常弹出。
2. 仅使用一个有外部供电、无视频连接的纯 USB 3 坞，接这一个测试 U 盘。拔掉其他外设。上行口须完成 5 V PD 协商，两次读数都在 4.75 至 5.25 V，UCSI、方向、GPIO11、温度和六路电源核验通过。下游插口须已供电。当前一线通显示器的 Pin C 占用四条高速通道，不适用此测试。
3. 在安装对应内核后，保持屏幕亮起。管理员可使用同一受信目录下的 `sh nx729j-pipe.sh read-marker`，依赖同版 nx729j-host.sh。继承的高速链路不满足条件时停止。另有一次性的 `cold-read-marker` 入口，仅用于明确需要从停用的 USB PHY 启动的情况。须先满足 [PHY 冷启动条件](nx729j-usb3-warm.md)。两种入口都不会自动改用另一种模式。
4. 结果须同时包含 `host=hub step=marker` 对应字段、`halted=1`、`matched=65536 verified=1 unresolved=0`。冷启动还要求 `isolated=1`。mbps 是主机与 Hub 的链路速率，downstream 是 Hub 与测试盘的速率。两者均非实际拷贝速度。任何阶段失败时保留状态，不在同次启动内反复尝试。

## 接入范围

- [xHCI 入口](../package/NxHub.h)维持专有 SID 0x40 与原有 128 KiB 窗口。只使用两个设备槽。前八次完成先取 Hub、配置和 BOS。仅专用命令继续设置 Hub 层级并核对端口状态。普通 probe 与键鼠路径没有文件请求。
- [传输](../package/NxSuperRead.h)要求自供电、最多八口、无固定下游、具备过流保护的 Hub。两次扫描必须只有一台已连接设备。仅清除已观测的连接、复位变化，向它所在的下游口发一次正常复位。不切换端口供电，不触碰 USB 2 伴随口和显示通道。10 Gb/s 上行用 Hub 扩展状态中独立的速度编号匹配 BOS，要求单通道对称。
- [批量协议](../package/NxBulkOnly.h)仅接受单接口、无备用设置、无流、最大声明电流 496 mA 的 SCSI 透明 BOT 设备。仅 LUN 0，逻辑扇区 512 字节。Bulk OUT 只有 31 字节命令头，命令为 INQUIRY、TEST UNIT READY、REQUEST SENSE、READ CAPACITY(10) 与 READ(10)。不支持 UAS、挂载、任意读取、介质写入或自动复位恢复。
- [文件检查](../package/NxMediaCheck.h)支持裸卷或 MBR 首槽单 FAT16、FAT32 分区。仅找根目录开头的短文件名，不支持 GPT、exFAT、长文件名或碎片。检查簇范围、FAT 副本和链尾。分四次、每次 16 KiB 检查固定内容，最后复核卷、目录与簇链。不输出卷名、序列号、地址、容量和实际数据。确认控制器停机且仍有映射归属后清空批量缓冲区。
- 用 `python -B -m unittest tests/test_nx729j_media_check.py tests/test_nx729j_host_start.py tests/test_nx729j_pipe_tool.py` 复测。协议对照 Linux 6.18.66 的 [hub.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/core/hub.c)、[xhci.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/host/xhci.c)与 [transport.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/storage/transport.c)。
