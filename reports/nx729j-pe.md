# NX729J Linux PE 与 macOS 启动日志

Linux PE 在手机内存中运行。主机可通过 USB 查询 Linux 运行时间、在线 CPU 数量和日志区状态。XNU 与 Linux 分别启动，PE 只能读取上次写入存储的 XNU 消息。崩溃前尚未写入的消息无法恢复。

## 构建与验证

[实机验证的构建 51531660233](https://github.com/GZX0/nx729j-macos/actions/runs/51531660233) 使用提交 `0c851e5`。该次 PE 镜像为 42,754,048 字节，SHA-256 为 `4a75358ab7f54616468d4e5c39e91f451eb93dfb27ec333620d5f148358552f8`。新构建的时间戳可能改变摘要。

在此分支的 `package.yml` 中选择 `linux-pe`。该任务不需要 Apple 文件或账户信息。下载 `nx729j-linux-pe`，核对 Actions 记录中的摘要与本地文件。解压后在仓库根目录执行：

```sh
python scripts/check-nx729j-pe.py ../nx729j-linux-pe
```

脚本检查下载包中的摘要、Android v4 头、ARM64 引导代码、设备树、内核配置和内嵌 initramfs。摘要文件与镜像来自同一构建，需独立核对构建来源。内核、设备树与静态 PID 1 均包含在 `nx729j-pe.img`。保留手机原来的 vendor_boot 和 dtbo。准备好能回到 fastboot 的按键组合和已知可用的原版 boot 镜像，再切换当前槽的 boot。不要将 PE 写到 userdata、vendor_boot 或 dtbo。

## 从主机检查

主机需要 Python 和 pyserial。手机启动 PE 后运行：

```sh
python scripts/nx729j-pe.py --observe 40
```

仅连接 USB CDC ACM，VID:PID 为 `1d6b:0104`。原版协议支持 `status`、`window`、`messages`、`fastboot`，本分支另加可选的 `slots`、`touch` 和 `wcn`。没有网络服务、通用 shell 或分区刷写接口。固件和 Linux 启动时会初始化硬件，PE 用户空间只以只读方式打开唯一匹配的 userdata，且不挂载手机存储。

| 返回值 | 含义 |
| --- | --- |
| `userdata=matched` | 发现唯一同名分区且大小匹配 256 GB 版布局，尚未验证 APFS |
| `userdata=unavailable` | 分区未就绪、识别失败或大小不匹配 |
| `window zero` | 预留的最后 32 MiB 全为零 |
| `window nonzero` | 有非零内容但没有 SHLOG001 标志，不导出内容 |
| `window unreadable` | 读取失败，不能推断日志是否存在 |
| `window shlog` | 检测到标志，继续校验版本、绝对 LBA、块数和消息区后才解码 |

## 记录一次 macOS 启动

按[诊断内核重打包流程](nx729j-build.md)在带 NXRUN 的安装配套内核上，将 `--progress` 换成 `--pe-log`。第 1 项保留 `log=0`，第 2 项 **macOS - save log for PE** 使用 `log=1`。两项都沿用原来的 Data 卷和默认 1 GiB 保留区。没有初始化、自动启动或自动复位。第 2 项会写入预留日志区，可能覆盖上轮记录。只用于按本仓库布局安装的 256 GB 机型。

测试后回到 fastboot，将同一槽的 boot 切换为已验证的 PE。日志应保存在仓库以外的私有目录中。下面的命令只创建新文件，成功读取后请求进入 bootloader。确认 fastboot 已重新枚举后再恢复配套 macOS boot。

```sh
python scripts/nx729j-pe.py --verify --out ../private-msgbuf.txt --fastboot
```

`messages` 读取固定格式的 4 KiB 头和 128 KiB 消息区。工具支持线性和环形消息。核对 boot ID、运行时长、轮次及错误计数，避免将残留日志误当作最新启动。若未找到日志，工具不会创建空文件。没有 USB 连接或复位未生效时，手动回到 fastboot。

若串口读取不完整，保留 PE，重新读取到新文件并核对摘要。已经保存日志时可用 `python scripts/nx729j-pe.py --fastboot-only` 单独请求重启，无需再次传输消息区。收到确认后仍须通过 `fastboot devices` 检查实际模式。

## 实机结果

最初的内核将 `PHY_QCOM_QMP_COMBO` 编成模块，内嵌的 initramfs 没有模块。只保留 USB 2.0 PHY 的对照镜像卡在 DWC3 控制器软复位，返回 -110。恢复两路 PHY 引用并内建组合 PHY 后，Windows 识别 CDC ACM，Linux 6.18.66+ 报告 8 核在线，运行到 282 秒仍能响应，并通过 USB 命令成功回到 fastboot。测试仅切换 boot_a。

第 2 项 macOS 测试在黑屏后读回 77,235 字节消息，三次完整回读的摘要一致。写入器记录了 3 轮，最后一轮距写入器启动 4 秒，写入错误为 0。该时间与系统总运行时间不同。最后可见第 4 次看门狗 PING 在 6005 ms 返回 0，NXRUN 在 4015 ms 报告 72 个进程、8806 次根卷读取、51 页持久化写入及零累计读写错误。两个计时器起点不同。

`prng_seedctl` 非零退出后，launchd 仍然报告 `Early boot complete. Continuing system boot.`，随后执行了 `watchdogd`、`launchservicesd` 和 `logd_helper` 等。日志中存在显示对象未挂接的提示，没有确认 WindowServer、登录界面或崩溃原因。下一轮应缩短记录间隔，覆盖最后一次成功写入到黑屏之间的时间。

## 复测与显示诊断

随后两次启动均完成四个卷的挂载。一次记录到 `WindowServer` 和 `loginwindow` 执行，约 142 毫秒后日志截止，未确认首帧。另一次最后记录到 `systemstats_boot`，黑屏后 Windows 检测到 `19D2:0112`。三次的最后一个进程不同，三轮落盘时的读写错误计数都为零。仅凭这些记录无法确定复位来源。

在上述重打包流程中，用 `--pe-burst` 替换 `--pe-log` 可生成带 **macOS - 250ms display log** 的第 2 项。需要带有以下三种标记的配套内核。第 1 项沿用原来的 `nx-run=1 log=0`。第 2 项使用 `nx-run=2 log=1`，前 12 秒内最多 48 轮，轮间休眠 250 毫秒，之后恢复 2 秒。实际间隔还包括写入和同步耗时。短时额外写入可能影响启动时序，旧版 PE 菜单镜像应保留作对照。

| 消息 | 判读方法 |
| --- | --- |
| `NXLOG` | `ms` 从记录线程准备好时开始。用相邻轮次的时间差和上一轮处理耗时 `prev_us` 判断额外开销。消息出现不保证整轮写入完成，核对 PE 读回的头部。 |
| `NXDISP` | `kext=0` 表示加载调用成功。依次查看对象分配 `alloc`、服务类型 `service`、显示参数 `edid`、初始化 `init` 和挂接 `attach`。前提不满足时后续操作会跳过。 |
| `NXFRAME` | `valid` 为通过校验的交换请求，`kick` 为驱动尝试处理，`copy` 为复制路径，`blank` 为请求空白帧，`flip` 为翻转，`retire` 为完成处理，`reject` 和 `why` 为拒绝计数和原因。通过校验时会交出文字控制台。单个计数不能证明面板实际显示了有效内容。 |

串口工具整包接收消息帧。短读时丢弃残包，检查状态后重新请求，最多三次。若三次都失败则不写输出文件。`--verify` 会独立读取两次完整的 135,168 字节，逐字节比较头部和消息区。若两次不一致或找不到日志，工具停止，不新建文件，也不发送重启命令。仍需与上次启动编号对比，排除旧记录。

## 250 毫秒日志与单核对照

实机首次多核短间隔测试读回 65,334 字节消息。两次读取的完整 135,168 字节前缀相同。头部记录 17 轮、零写入错误。第 5 轮报告上一轮耗时约 542 毫秒，说明轮次之间的间隔可能远超 250 毫秒。最后一轮开始于记录线程的 4572 毫秒处，距首次看门狗 PING 约 6.395 秒。

四个 APFS 卷均有 `mount-complete`。最后一次进程启动记录为 PID 16，未观察到 WindowServer。这次 `NXDISP kext=0 alloc=0 service=0 edid=1 init=0 attach=0` 将问题定位到 `allocClassWithName("IODisplay")` 返回空。EDID 已有，未执行初始化和挂接。已保存的帧采样均为零，无法据此确定硬件复位原因。最后一条看门狗 PING 返回 0，STATUS 的 x2 在连续 PING 之间仍然递增，不能仅凭返回值证明硬件计时器已重置。

使用同一份诊断内核，将 `--pe-burst` 换成 `--pe-single`。第 2 项 **macOS - 250ms single CPU** 仅将 `smp=1` 改为 `smp=0`，由 ArmCpu 跳过次级核心启动。保留中断选项、内核时基、控制台、预留区和 Data 参数。第 1 项仍是多核且不记录，不能拿它当作有日志的多核对照。切换测试前先保存上一轮日志。比较两个独立启动编号、次级核心上线记录、四个卷的挂载、看门狗响应时间和最后一个完整写入轮次。

## 对照结果和下一轮诊断

下表统计三次独立启动，均有两次完整读回且逐字节相同。时间以日志中的标记为准，不能直接当作黑屏时间。

| 条件 | 次级 CPU 上线行数 | 完成挂载 | 保存轮数 | 最后 NXLOG | 距 UFS 启动消息 | 最后可见进展 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| 多核，接电脑 | 7 | 4 | 17 | 4572 ms | 4.761 s | PID 16 init_featureflag |
| 单核，接电脑 | 0 | 2 | 17 | 4736 ms | 4.909 s | 正在挂载 Data |
| 多核，菜单处拔线 | 7 | 4 | 20 | 4783 ms | 4.972 s | PID 32 init_exclavekit |

三次均黑屏，均记录到第 4 次 PING 返回 0、零日志写入错误和零有效交换请求。单核日志中仍有 8 个 processor_init 拓扑记录，只有多核出现 cpu 1 至 7 online。拔线对照来自[一加扩展坞复位报告](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/13)，该项目是 SM8750 USB 主机模式，红魔接电脑的情况不同。以上结果不支持将多核启动、USB 连接或某一进程作为黑屏的必要条件。

从 [UniXNU GopFramebuffer](https://github.com/UniXNU/GopFramebuffer/blob/06b3fbf5d403ccf80c6b7395333945b3e47aa37a/NativeLegacyDisplay.cpp#L3892) 和 [Apple IOGraphics](https://github.com/apple-oss-distributions/IOGraphics/blob/76285384ff0ce63965a21b8023bf6d7e447fcc19/IOGraphicsFamily/IODisplay.cpp#L138) 可以看到，前者尝试创建 IODisplay，后者将其定义为抽象类，并提供具体子类 [AppleDisplay](https://github.com/apple-oss-distributions/IOGraphics/blob/76285384ff0ce63965a21b8023bf6d7e447fcc19/IOGraphicsFamily/IODisplay.cpp#L1766)。本次 26C5035r 内核集合中 IOGraphicsFamily 的 IODisplay 元类分配函数也直接返回空。该对象用于提供 EDID 和容器标识，挂接成功不代表屏幕已出图。

配套内核支持两组互斥的手动测试，用下列参数替换 `--pe-burst`。两版仅第 2 项记录日志，控制项不启动以下测试。诊断线程在前 24 次 PING 后额外读 STATUS，比较 `status`、`x2` 和 `post`、`after_x2`。参考[同机型看门狗补丁](https://github.com/2713385115/UniXNU-nx729j/blob/46add97ddd70ed9e758204880a7674c8f1654590/patches/stage7-wdt-keepalive.patch) 与 [Fuxi 继承模式](https://github.com/UniXNU/UniXNU-fuxi/blob/1882c572e67fd6e83c5baee7b3da79c0773e9290/package/BootReset.c#L226)。没有调整超时或停用看门狗。

- `--pe-panel` 生成 **macOS - AppleDisplay log**。在加载成功但基类分配失败时尝试 AppleDisplay，要求其可转换为 IODisplay，再沿用原有 EDID 初始化和挂接逻辑。查看 `NXPANEL`、`NXDISP` 和 `NXFRAME`。不调用新对象的 start 或 registerService。
- `--pe-wait` 生成 **macOS - wait 8s then boot**。只暂停 BSD 启动线程，记录线程和看门狗继续工作。若 `NXWAIT step=8` 和 `NXWAIT resume` 出现，再检查后续挂载。若只写到第 4 或 5 秒，先检查存储交接和更早的定时事件。需区分日志停止和整机停止。此项不会启用 AppleDisplay 回退。

## 缩小黑屏范围

下列测试使用同一内核，均已双读确认。时间从同一轮的 `sheng pm policy: registered` 到最后一条保存的带时间戳消息计算。[ShengSleep](../package/ShengSleep.cpp) 调用 [ShengPowerPolicy](../package/ShengPowerPolicy.cpp) 时打印该标记。它只能近似表示驱动探测阶段的起点，无法精确标定摄像头工作线程的启动时刻。

| 第 2 项 | 相对时间 | 观察结果 |
| --- | ---: | --- |
| `--pe-panel` | 4.417 s | AppleDisplay 分配、类型、EDID、初始化、挂接均成功，尚未看到交换请求 |
| `--pe-wait` | 3.611 s | 8 次等待均完成，恢复启动并挂载四卷，采样已切回正常周期 |
| `--pe-no-display` | 4.390 s | 只把 `offline-legacy-register` 改成 0，保留文字，未出现 NXDISP，launchd 完成早期启动，末次采样有 80 个进程 |

三次均黑屏。另三次高频记录（多核、单核、拔线）分别为 4.393、4.360、4.418 秒。上述值是日志能确认的运行时间下限。五次高频记录的最后一轮都落在 4.5 秒之前，按当时的 250 毫秒采样周期，下一轮预计会跨过 4.5 秒。

[LegacyDisplayProbe.cpp](../package/LegacyDisplayProbe.cpp) 在判断是否有待发布显示对象前调用摄像头探测。旧的 [CameraProbe.cpp](https://github.com/GZX0/nx729j-macos/blob/cd78904ad4a28d0a230b686f72ea353f03ecef54/package/CameraProbe.cpp) 在 macOS 上默认启动线程，休眠 4500 毫秒后调用 [QcomCamera](https://github.com/UniXNU/QcomCamera/tree/e84684dd850a3c9e4bd5dd3c1ed680af861c92af) 的硬件探测，成功后还会启动虚拟 UVC。关闭 USB 或显示注册都无法阻止这个线程。

`--pe-no-camera` 在两个启动项中都指定 `nx-panel=1 cam=0`，第 1 项不写预留日志，第 2 项 **macOS - no camera log** 与 `--pe-panel` 第 2 项仅差标题和 `cam=0`。两项均保留已安装的 Data，没有初始化或定时重启。比较时记录 4.5 秒以后的进展、是否有有效帧和设备实际画面。即使能够启动，也不能据此定位到某个摄像头寄存器。

## 关闭摄像头后的图形启动

实机只修改 `--pe-panel` 第 2 项的摄像头开关后，屏幕连续刷新数分钟。PE 双读一致，写入器运行 **390 秒**，共 238 轮，零写入错误。128 KiB 消息环已覆盖启动开头，保留的 81 条 NXFRAME 采样均为零，最后一条 NXRUN 在 32.44 秒报告 158 个进程，读写错误均为零。这是首次持续跨过此前的复位时段。仍未看到图形。新编译的 [CameraProbe](../package/CameraProbe.cpp) 默认不创建工作线程，旧内核重打包时应明确使用带 `cam=0` 的菜单。不要在本机上启用平板摄像头。

后续测试沿用相同内核、原系统卷、原安装种子和持久化 Data。构建方式见[重打包说明](nx729j-build.md)，最后一个模式参数使用下表中的一项。第 1 项关闭预留日志，第 2 项开启日志。两项都需要手动选择，保留 `nx-panel=1 cam=0`。有有效交换时显示驱动才接管文字控制台。

| 模式 | 相对上一版的改动 | 目的 |
| --- | --- | --- |
| `--pe-no-camera` | 关闭摄像头工作线程 | 复查此前的复位窗口 |
| `--pe-timesync` | 仅增加 `ethernet=1`，保持 `wifi=0 awdl=0 usb=0` | 让 [IOTimeSyncFamily 通过 en0 取得时钟标识](../package/ShengEthernet.cpp) |
| `--pe-metal` | 恢复原包中完整的 373 项 NGPUADD2，并设置 `gpu-addon=1 gpu-power=9 gpu-metal=1` | 测试 [Adreno 740 硬件初始化和 Metal 发布](../package/GpuPowerProbe.cpp)，保留 GOP 输出及 CPU 拷贝 |

TimeSync 版实测记录 518 秒、298 轮、零写入错误。可见 IOTimeSyncDaemonService 注册 WindowServer 和显示类型查询，保留的消息中有 14 条 WindowServer 以信号 6 退出。重复出现的 xpcproxy 状态 0x4e00 属于另一进程，无法据此推断具体失败服务。尚无证据能确定 WindowServer 终止的具体原因。

Metal 版会访问 GPU 硬件并安装原包组件到 Data。它不会初始化 Data。回刷精简镜像只能切换启动参数和载荷，无法撤销已写进 Data 的文件。该模式保留 `gpu-dcvs=0 fb-gpu=0 dpu-scanout=0`，不启用平板的调频、硬件扫描输出和 USB 走线。测试时应留存已验证的无摄像头版本，设备异常发热或再次复位时停止测试。

## 红魔图形启动实测

以下各项均保留持久化 Data，关闭摄像头与平板的 DPU 扫描输出。前三项双读一致，写入错误为零。每行时长取自本次日志写入器。消息环仅有 128 KiB，保留记录的长度不同，不能直接比较总故障数。

| 模式 | 观察结果 |
| --- | --- |
| `--pe-metal` | 黑屏。756 秒、418 轮，保留 146 次 GPU 重启及 12 次挂起中断。 |
| `--pe-one-ring` | 关闭 GPU 抢占和逐次进程跟踪。108 秒、97 轮，保留 140 次 GPU 重启及 32 次挂起中断。末次 NXFRAME 记录 14 次提交、复制和回收，拒绝 0 次。随后可见第 32 次复制，大小 11,070,720 字节。机主仍看到黑屏。 |
| `--pe-cpu-tables` | 单队列加 `gpu-ttbr=1`。118 秒、98 轮。仅保留最后约 2.51 秒，出现 440 条完整的空闲进程清理消息，无法从这段日志判定 GPU 挂起是否消失。 |
| `--pe-nx-gpu MBN` | 回到单队列配置，改用 NX729J 厂商签名固件并启用独立统计。机主确认第 2 项显示登录或锁屏画面。双读一致，232 秒、159 轮，写入错误为零。末次统计有 2180 帧通过校验、复制和回收，2227 次 GPU 提交，挂起、重启和失败计数均为零。 |

GPU 重启按 `gpuRestart pre-reset` 出现次数统计。此前的帧复制记录无法说明画面内容。红魔版是本轮首次观测到可辨识的 macOS 界面。不同启动之间还有日志配置及 Data 状态差异。此前小米固件的认证返回值没有保留下来，不能据此断定全部黑屏均由认证失败造成。

### 消息环覆盖时的独立统计

[新版 PE](../package/nx729j-pe/init.c) 可额外读取启用了 `log-sys=1 log-gpu=1 log-display=1` 的启动记录。旧构建 51531660233 仅支持原有消息读取。更换 initramfs 后的 1696 字节 `slots` 报告已在这台手机上验证。末轮仍保留的 40 条 GPU 记录中，最后一条 ZAP 行为阶段 5，无法从它判断最终阶段。

```sh
python scripts/nx729j-pe.py --verify --out ../private-msgbuf.txt --slots ../private-slots.txt
```

采样限定为仍保留的第 0、8、16、24、32、40、48、52、60 号记录和末三条，去重后最多 12 条。PE 端按写入序号、标签和物理时钟检查归属，只返回 1696 字节的数字报告，不允许主机指定读盘地址。主机再核对启动编号、轮次和时间，双读一致后才输出。缺少统计表示没有相应记录。若采样失败，去掉 `--slots` 可单独保存消息环。

查看 `[zap]` 的阶段和各步返回值。阶段 9 表示厂商固件已认证且安全模式切换命令完成。结合 `[gpu]` 的提交和恢复次数、`[tables]` 的实际切换模式、`[swap]` 的帧数与 `[pages]`、`[bo memory]` 的内存数据判断后续状态。完整日志只在本机保存。

## 外设计数

使用[对应的第 2 启动项](nx729j-build.md#触摸和无线分开验证)后，若需要排查故障，回到 fastboot 并换用支持该命令的 PE，避免再启动 macOS 覆盖记录。以下两行分别用于两次不同的试验，输出路径必须是新文件。

```sh
python scripts/nx729j-pe.py --verify --out ../private-msgbuf.txt --slots ../private-slots.txt --touch ../private-touch.txt
python scripts/nx729j-pe.py --verify --wcn ../private-wcn.txt
```

- `touch` 返回 544 字节的采样报告。只统计处理次数，不记录触摸坐标。阶段 1 为 HID 注册，2 为时钟与引脚映射，3 为 SPI DMA，4 为复位和数字供电，5 为模拟供电，6 至 8 为芯片版本、长度和 IC 信息校验，9 为相对指针事件循环。直触事件循环中，10 表示等待 HID 事件服务，11 表示已向事件服务写入内屏标识，12 表示写入失败。`error=-60/-61/-62` 分别表示读失败、清状态失败和连续 16 次坏帧。`sent` 增长表示 HID 调用成功，系统是否在触点位置响应仍需实测。
- 单独使用 `--wcn` 仅请求两份 640 字节的数字报告，不取消息环。阶段 1 为映射完成，2 为 GCC 与引脚快照，3 表示电源与时钟条件满足并读取了根端口。GPIO 字段低、中、高字节分别对应 80、82、94。阶段 2 的根端口字段是占位零。`root_id` 属于根端口，不能据此判断 WCN7850 已完成枚举。不要从这些计数推断 Wi-Fi 或 SSH 已经可用。

## 参考

- [红魔 8 Pro 主线 Linux 的板级设备树和引导代码](https://github.com/KFCheems/nx729j-mainline-linux/tree/fcd37871e01c5fca37d1fb2859a54469647ed132)
- [一加 Pad 2 Pro 的独立安装环境](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/main/docs/ARCHITECTURE.md)
- [ShengUfs 日志预留区](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/NativeUfs.cpp)及[本仓库的 BootLog.c](../package/BootLog.c)
