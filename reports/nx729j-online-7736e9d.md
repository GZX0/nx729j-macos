# 红魔 8 Pro · 7736e9d 真机验证

2026 年 12 月 31 日，NX729J，macOS 27.3 arm64。[构建记录](https://github.com/GZX0/nx729j-macos/actions/runs/52884121219) · [本次内核](https://github.com/GZX0/nx729j-macos/tree/7736e9d877a49609f001b7fb775cff10a00f9f8b) · [上版对照](nx729j-online-0c35cef.md)

**已进桌面并自动联网，USB 数据仍不可用。** ADSP 主固件已装载，系统停在主 DSP 复位前的中断复查。当前开机只尝试一次，已完成清理，未请求 GLINK 或 UCSI。未接 Hub 或显示器。

## 写入与系统回归

本次仅写入一次 `boot_a`。镜像 `nx729j-7736e9d-adsp-online-gpu.img` 大小为 71,536,640 字节，SHA-256 为 `21138f82632c9d51452e15af16748a889c568c018c6ab5330e3c9d9ee1fe3ec6`。fastboot 的额外只读查询 `fetch:super` 不受支持，发送和写入均为 OKAY，退出码为 0。单独核对回执后重启成功。电脑镜像已回读，手机分区未回读。未写入 super、系统卷或 Data 镜像。

| 项目 | 这次实测 |
| --- | --- |
| 账户与存储 | 原账户自动登录设置保留，192 GiB Data 的 64 KiB 样本与上次一致。最后采样时写入 118,850 次，读写错误均为 0。抽样不能替代整卷校验。 |
| Wi-Fi 与 SSH | 2437 MHz，WCN7850 处于 st=17，err=0。ADSP 清理完成后和 10 分钟自动熄屏后均可继续 SSH 操作。 |
| 屏幕与触控 | 物理 2480 × 1116，逻辑 1240 × 558，缩放 2×。亮度读回 1153。触控 43 帧，无坏帧。电源键未实按，本轮未复测唤醒。 |
| GPU 旋转 | 签名程序摘要与构建产物一致，仅启动一次。首次采样为 GPU 718、CPU 4，末次为 GPU 752、CPU 4，失败、过期、关闭均为 0。未测刷新率或直接扫描输出。 |
| 温度 | 41 个测点有效，ADSP 退出后 CPU 55.1 °C、GPU 43.6 °C。熄屏后分别为 49.5 °C、41.2 °C，三组 TSENS 告警均为 0。 |
| 电脑直连 | 首次 Type-C 状态双读不一致，已丢弃。再次采样为 CC2 受电，VBUS 存在，CDP 输入限流 1.5 A，OTG 关闭。充电控制器报告 disabled。未测电池充电电流。 |
| 共享电源 | L15B 的首个同址资源为 `other@0`，只能确认偏移为 0，名称未被识别。尚无依据将其与本次 ADSP 失败关联，未更改供电。 |
| 电池监视器 | [PM8550B](nx729j-bcl-next.md) 的 0x747 页返回 09/02、版本 04/02、参数 47/00，尚未读到使能位、电流、电压或电量。 |

## ADSP 在哪一步停下

已依次完成 IPCC 接管、父中断、PDC6 引脚、SPI486 边沿配置和看门狗使能。TCS1 供电请求成功，12 KiB DTB 和 66,048 KiB 主固件装载完成。下列日志复读两次，内容相同。

```text
NXADSP route phase=2 why=7 line=261 flags=61 masked=61 reads=1
NXADSP receipt rc=-5 irq=3/3 empty=0 aop=3 id=ffffffff wrote=0
NXADSP gate rc=-16 first=2 id=0 flags=63/67/73 waits=6 last=2 id=0 flags=63/67/73 ack=3/3
NXADSP ipcc pre=0 phase=0 fault=0 id=0 ack=3 votes=20000
NXADSP exit stage=-5 err=-16 last=9 cleanup=0 spi=0 watchdog=6 mask=0
```

上版的 `ffffffff` 是初始值。本轮 `reads=1` 证明驱动在屏蔽 INTID261 后确实读到了空队列。普通中断处理程序此前已处理 3 次 AOP 消息，专用路径未写入额外确认。`empty=0` 仅统计普通中断处理程序进入时遇到空队列的次数。日志中的 `last=...67...` 来自屏蔽前，尚不清楚重新使能后是否会再次挂起。

主 DSP 未收到 PAS1 AUTH_AND_RESET。最终状态 `2222244430`，UCSI 离线，代次 0。xHCI 控制器、USB 主机、设备、接口均为 0。现有内核不可在线替换这段启动逻辑。

## 同一镜像的两种启动策略

**以下改动只在本地源码中，手机仍运行 7736e9d。** 本轮 SSH 执行[在线工具](../scripts/nx729j-adsp-online.sh)的只读查询，得到 `stages=2222244430 policy=unavailable`。这次开机没有再次请求启动。手机普通用户进程执行了 ARM64 模拟测试，覆盖 GIC、IPCC、供电、策略选择、PDC 等待中断、L15B 资源表和 BCL 超时。模拟结果不能代替硬件验证。

下一版优先在线选择 **adaptive**。新内核允许从 SSH 选择一次策略。若更换策略，正常重启同一镜像后重新准备各阶段即可。两种策略均保留中断归属、供电、共享内存、看门狗和固件检查。

| 路径 | 空队列的处理条件 |
| --- | --- |
| standard | 要求 QMP 发送前记录计数后又发生 AOP 确认，且消息长度归零、通道从 Sending 回到 Open。计数本身不能确定消息属于哪一笔事务。 |
| adaptive | 包含标准路径。没有新增 AOP 确认时，额外允许以通知前读回完整的 100 字节长度（0x64）和上述事务完成状态为依据。恢复中断后再等 2 ms，检查迟到的事件。 |

两种策略都要求屏蔽时标志为 0x61、历史计数吻合、普通处理程序未遇到空队列。两次读取空队列之间复核三条中断的归属、路由和计数。空队列路径不写确认、不修改计数，也不清除 GIC 挂起位。恢复后须读到 0x63，再完成全量复查。重新挂起、计数变化或新事件会停止空队列路径。

## 下次在线操作

1. 在新内核完成原有的 IPCC、父中断、PDC6、SPI486 和使能步骤。用 `sh scripts/nx729j-adsp-online.sh status` 核对 `stages=2222210040 policy=selectable`。仅这组状态允许提交。脚本可由 SSH 发送到手机，默认只查询。
2. 在手机端用管理员权限运行一次 `sh scripts/nx729j-adsp-online.sh adaptive`。需要标准对照时单独选择 `standard`。脚本复核 PDC6 后等待 1 秒，满足内核规定的 500 毫秒至 30 秒采样窗口，再检查状态并提交。请求回执不代表 ADSP 就绪。失联或报错后先读状态，不自动重试。
3. 读取 `sysctl -n kern.nxload`，也可在电脑执行 `python scripts/nx729j-live.py --ssh USER@HOST --hardware adsp-load`。缓存不访问实时寄存器。`receipt=none` 表示尚无专用回执，正常中断路径也可能不经过此分支。
4. 主 DSP 收到真实 SMP2P READY 且固件、TCS 状态通过复查后，才分别请求 GLINK 和 UCSI。随后还要验证 Type-C 角色、主机控制器、USB 设备枚举与外接显示。没有强制 VBUS、OTG 或电压。

| 缓存字段 | 解释 |
| --- | --- |
| receipt | 0 仅表示专用回执处理完成。−16 表示 AOP 计数条件不满足，−17 表示没有成功的启动事务，−18 表示自适应轮询分支未读回 100 字节。与旧日志的 `gate rc=-16` 分开判断。 |
| base、posted | 发送前 AOP 确认数，通知前是否读回完整长度。 |
| gate、post | 最终中断检查通过或停止，复扫时 IPCC 标志。0 表示未取得复扫标志。若 `receipt=0 gate=stop post=67`，说明恢复后的复扫又读到挂起。 |
| delta | 位 0 代表中断计数变化，位 1 代表 AOP 确认变化（扣除专用路径已计入的一次确认），位 2 代表空队列计数变化。值 5 表示中断和空队列计数均发生变化。 |

## 本地验证记录

驱动提交为 `769ed1a`。本地分支 `build/nx729j-adsp-adaptive` 上的 `afe4a8e` 直接基于 `7736e9d`，已逐项核对 21 个文件的 Git 对象和文件模式。该分支不含本地实测记录，尚未推送或构建。

多轮回归共 526 个不同的测试用例通过，包括首次因依赖不全跳过、随后补跑的 8 项。最后一次针对改动的 159 项全部通过。手机普通用户进程另跑过 4,247 个 ADSP 核心检查点和 74 个 BCL 超时注入点。前后两次只读状态相同。电脑本地的 `nx-adaptive-7736e9d/verified-tests.json` 保存测试编号和输入摘要，`ci-52884121219/verified-online.json` 保存已刷版本的实测摘要。
