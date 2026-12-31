# NX729J · ADSP 看门狗 PDC6 读回

## 0c35cef 实机结果

2026-12-31，[本轮分阶段镜像](nx729j-online-0c35cef.md)手动请求接管、预留、引脚、SPI、使能和启动各一次。控制值依次为 `0000000010 → 2000000010 → 2200000040 → 2220000040 → 2222000040 → 2222210040 → 2222220030 → 2222244430`。PDC6 使能和 SPI486 边沿配置通过，DTB 为 12 KiB，主固件为 66,048 KiB。

```text
NXADSP receipt rc=-4 irq=3/3 empty=0 aop=3 id=ffffffff wrote=0
NXADSP gate rc=-16 first=2 id=0 flags=63/67/73 waits=6 last=2 id=0 flags=63/67/73 ack=3/3
NXADSP ipcc pre=0 phase=0 fault=0 id=0 ack=3 votes=20000
NXADSP exit stage=-5 err=-16 last=9 cleanup=0 spi=0 watchdog=6 mask=0
```

六轮等待期间确认计数保持 3。该版本唯一返回 `receipt rc=-4` 的位置是屏蔽 INTID261 并等写入完成后的三路复查。消息回调尚未执行，`id=ffffffff` 是变量初值，无法判断队列是否为空或消息来自谁。0c35cef 要求屏蔽后仍能看到 Pending，即标志为 0x65。该位可能随屏蔽消失，也可能是其他线路、计数、所有权或目标核的复查失败。该内核没有记录当时的实际标志。

未发出主 DSP 的 PAS1 AUTH_AND_RESET，清理返回 0。后两级值 4 表示前级失败后不再接受请求。没有执行 GLINK 和 UCSI，也没有在本次开机重复启动 ADSP。

### 后续本地改动

[ArmCpu](../patches/nx729j-armcpu.patch) 和 [ADSP](../package/AdspProbe.cpp) 改用独立接口 `armcpu_nx_ipcc_receipt`。旧接口与两次回调的参数不同，构建时不能混用。新代码只在原有供电、PDC、SMEM、邮箱和中断条件通过时工作。

1. 锁内复核三个独占中断、目标核、优先级和计数。只屏蔽 INTID261 等待 RWP 完成，要求屏蔽后两轮读数一致且为 0x65 或 0x61。0x61 还要求历史中断与 AOP 确认一一对应、无空中断。两种状态都不能代替消息来源校验。
2. 首次回调只在显式确认模式下读来源。三路检查及屏蔽标志重新通过后，第二次回调复核来源。只有两次均为 AOP 的 ID 0、邮箱仍空闲、无新的中断或所有权变化时才允许一次精确确认。
3. 读回接收队列为空，检查挂起位自然消退、屏蔽状态 0x61、恢复状态 0x63。仍需原有双重中断检查和 SMEM 校验。没有直接写 GIC 的 Pending 或 Active 位。任何失败都停止启动。

| 新日志 `NXADSP route` | 解读 |
| --- | --- |
| phase | 0 未进锁内检查，1 屏蔽前，2 屏蔽后，3 二次核对，4 确认后，5 恢复后 |
| why | 0 未记拒绝，1 所有权或计数，2 无稳定读数，3 标志，4 目标核，5 控制器或运行状态，6 优先级，7 来源或邮箱，8 屏蔽或等待失败 |
| line、flags | 本轮检查的 INTID 和最近取得的稳定标志。为 0 时结合阶段判断有无完整采样 |
| masked、reads | 通过屏蔽复查时保存的标志、该专用回调实际读取接收 ID 的次数。成功应为 3 次，含确认后的空队列检查 |

[中断模型](../tests/nx729j_armcpu_irq.cpp)和[供电模型](../tests/nx729j_adsp_power.cpp)联合覆盖两种屏蔽状态、两次来源不一致、所有权和路由变化、确认后挂起不退等情形。手机普通用户进程中的两组 ARM64 UBSan 模拟均通过，仅使用模拟寄存器。以上改动未编入 0c35cef，尚无真机中断读数。

## e495789 实机结果与下一步

2026-12-30，分阶段镜像已进入桌面，电脑 USB 直连。通过 SSH 依次执行 claim、parent、pin、spi、enable、start，各一次。启动前两次读到 `masked=1 type_bits=6 enable_bit=1 wdog=71 spi486=edge guard=1 veto=0`。没有人为触发看门狗。

```text
NXADSP gate rc=-16 first=2 id=0 flags=63/67/73 waits=3 last=2 id=0 flags=63/67/73 ack=3/3
NXADSP ipcc pre=0 phase=3 fault=2 id=0 ack=4 votes=20000
NXADSP exit stage=-5 err=-16 last=9 cleanup=0 spi=261 watchdog=6 mask=0
```

三次各请求等待 1 ms 后，IPCC 的 INTID261 仍为 `0x67`，比正常的 `0x63` 多 Pending 位，没有 Active 位。37 和 518 正常。期间确认计数为 3，未增长。`gate` 的 id=0 不是消息 ID。进入清理时还没有受阻中断。到撤销所有权阶段，才记录到一次读取后被拒绝的 ID 0，对应 AOP。**启动前挂起的消息来源仍未知。**

供电、DTB 认证和主固件装载已完成。尚未向主 DSP 发出 PAS1 AUTH_AND_RESET。`votes=20000` 与 `cleanup=0` 确认两次 TCS1 完成和清理成功。最终控制项为 `2222244430`，本次开机不重复请求启动。未请求 GLINK 或 UCSI，`ucsi=offline gen=0`。Wi-Fi 为 `st=17 err=0`，最后一次采样 CPU 48.7°C、GPU 40.0°C，41 个测温点有效，无告警。电脑本地记录见 `ci-52774944108/ssh-stages.jsonl` 和 `device-trials.json`。

### e495789 之后加入 0c35cef 的 AOP 回执处理

先让普通中断处理程序接收消息，六次请求休眠 1、2、4、8、16、32 ms。仅当每次均为 `63/67/73`、接收计数不变、已有确认均来自 AOP，且供电、看门狗、共享内存和邮箱检查通过时，才尝试一次专用处理。

1. ArmCpu 在注册锁内复查三路所有权、目标、优先级和计数，只屏蔽 261。确认写入完成且标志仍为 `0x65` 后才允许回调读取接收 ID。
2. 回调要求处于显式确认模式，连续两次读到 AOP 的 ID 0 才精确确认一次。空队列为 `0xffffffff`。未知 ID、LPASS 消息和空队列均不会在此路径被确认。不会直接写 GIC Pending 位。
3. 要求队列清空、挂起自然消退至 `0x61`、恢复后为 `0x63`。随后仍执行完整的双重中断检查与 SMEM 复查。任何失败都停止启动，不重发供电申请或复位。
4. 发出 load_state 前及完成后核对邮箱位置、大小、握手和长度，写长度后按 Linux qcom_aoss 的做法读回再通知 AOP。清理时若 261 已屏蔽，TCS1 仍走独立的 37 路，QMP 等待到期时会复查长度。邮箱失效时拒绝写回旧址，记录 `cleanup=-6`。

| 新增日志 `NXADSP receipt` | 含义 |
| --- | --- |
| irq、empty、aop | 前后中断次数、空中断次数、累计 AOP 确认数 |
| id、wrote | 最近一次接收 ID 与是否发出精确确认写。未读取时 id 初值也是 ffffffff，不能单凭该值推断队列为空 |
| rc 0 | 专用处理成功，仍须核对 gate 和实际 READY |
| rc -1 至 -4 | 参数、所有权、屏蔽完成或屏蔽后的三路复查失败 |
| rc -5 至 -8 | 回调拒绝、挂起未消退、恢复前复查失败或恢复后复查失败 |
| rc -10 至 -15 | 前置条件、供电、首次中断采样、PDC、复采或交接前检查失败 |

电脑上通过 181 项驱动回归、37 项 USB 回归与 10 项 SSH 工具测试。手机普通用户临时目录中运行的状态、GIC 和供电三组 ARM64 UBSan 模拟全部通过。模拟只访问测试数据。此方案的第一次内核实测见页首。

## 7ecc54f 实机供电与复位前检查

2026-12-30，在线版启动到桌面并自动联网。电脑 USB 直连。SSH 分别发出一次 IPCC 接管、父中断预留、PDC6 配置、SPI486 配置、PDC6 使能和启动请求。未发出 GLINK、UCSI 或角色切换请求。

| 观察 | 实机证据 | 能确认的范围 |
| --- | --- | --- |
| 上次 f66edbc | 上一轮日志匹配到 `votes=18407` | LCX 7、LMX 4，TCS1 曾收到一次完成中断，退出时仍标有进行中的事务。未记录两个 CMD_STATUS 的实际值 |
| 启动前 | 两次独立读到 `masked=1 type_bits=6 enable_bit=1 wdog=71 spi486=edge guard=1 veto=0` | 父中断在授权启动前仍屏蔽 |
| 启动后 | `adsp st=-5 err=-16 slave=-1 items=30c aoss=1704 rsc=30000 tcs=1`，没有 TCS1 失败行 | 启动失败，未出现 SMP2P READY |
| 退出 | `NXADSP exit stage=-5 err=-16 last=9 cleanup=0 spi=261 watchdog=6 mask=0` | 供电申请、DTB 认证、主固件装载已完成。尚未执行主 DSP 的 PAS1 AUTH_AND_RESET。撤回供电申请和 load_state 完成 |
| 后续状态 | 控制项从 `2222220030` 变为 `2222244430`，`ucsi=offline gen=0` | 后续请求随启动失败关闭。未产生 USB 数据角色读数 |

在 `StLoaded` 时尚未向 DSP 移交供电。若此时 `nxBlockedSpi` 已置位，[nxReleasePower](../package/AdspProbe.cpp) 内的 `vote(0,0)` 会因 `nxRscAvailable` 失败而返回 `cleanup=-7`。实机为 0，因此最早的拒绝点指向最后一次 `nxCheckIrqs(7)`。退出行中的 261 在清理后读取，不能据此推断收到了未知消息。AOP 共享邮箱可先归零，中断回调在撤销所有权后才抵达。模拟可复现该时序，实机缺少当时的三路标志。

最后一次复测 Wi-Fi 为 `st=17 err=0`，CPU 47.5°C、GPU 39.6°C，41 个测温点有效，无温度告警。直连为 CC2 受电，VBUS 存在，DP 未激活。本机记录在 `ci-52726370189/device-trials.json`。

## e495789 复位前的 IPCC 检查

Linux 6.18.66 的 [sm8550.dtsi](https://github.com/gregkh/linux/blob/v6.18.66/arch/arm64/boot/dts/qcom/sm8550.dtsi) 和本机 A17 的七份基树都使用 SPI229 高电平汇总中断，GIC INTID 为 261。[qcom-ipcc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/mailbox/qcom-ipcc.c) 使用显式清除。这里仍只处理 AOP QMP、LPASS GLINK 和 LPASS SMP2P，分别对应接收 ID `0`、`30000`、`30002`（十六进制）。

仅在分阶段启动且三路中断标志唯一异常为 261 的 Pending 或 Active 时，最多等待三次，每次请求休眠 1 毫秒。每次仍须通过完整检查，等待中出现 Pending 还需比对该次采样后的确认计数。工作线程不读取 RECV_ID，不清除挂起位，不重发供电或 PAS 命令。读失败、未知消息、其他中断异常和配置变化仍阻止复位。

| 数字日志 | 读法 |
| --- | --- |
| `NXADSP gate` | 失败或等待后打印。first 和 last 为首次及末次检查项。flags 顺序为 37、261、518，正常值为 `63/63/73`。id 只在单路读取失败时有意义，ack 为已确认消息计数 |
| 检查项 0–5 | 0 通过，1 首轮读取失败，2 首轮标志不符，3 PDC 读取失败，4 复读失败，5 前后不一致 |
| 检查项 6–13 | 6 引脚，7 版本，8 使能字，9 SPI 配置，10 触发类型，11 所有权或运行条件，12 缺少确认，13 等待后共享内存或中断保护拒绝 |
| `NXADSP ipcc` | pre 为进入清理前首个受阻 INTID。phase 0 正常运行、1 清理中、2 供电清理函数已返回、3 正撤销或已撤销邮箱所有权。fault 0 无拒绝、1 读取前检查失败、2 读取后检查失败、3 未识别 ID。fault 1 时 id=ffffffff 表示未读取 |

构建前电脑端 181 项驱动回归、37 项 USB 回归和 8 项 SSH 工具测试通过。手机在普通用户临时目录运行状态、GIC 和供电三组 ARM64 UBSan 模拟，均通过。实机结果见页首。

## f66edbc 使能和首次启动实测

2026-12-30，红魔 8 Pro 进入 macOS 27.3 后自动连接 Wi-Fi。通过 SSH 分步执行。开机没有自动申请启动，初始 `type_bits=4 enable_bit=0`。电脑 USB 直连，未接 Hub。

| 本轮操作 | 独立读回 | 判断 |
| --- | --- | --- |
| 接管 IPCC | `ipcc=61 ipcc_ack=explicit ipcc_held=1` | 保留显式确认 |
| 预留 GIC518、配置 PDC6 | `masked=1 wdog=71 type_bits=6 enable_bit=0` | 父线保持屏蔽 |
| 设置 SPI486 边沿 | `spi486=edge spi_ones=2/7 bank_idle=1` | 共享配置符合预期 |
| 使能 PDC6 | 两次读到 `enable_bit=1 masked=1 type_bits=6 guard=1 veto=0` | 使能位验证通过。未主动制造看门狗事件 |
| 单次请求 ADSP | `fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4` | 预检通过，尚未执行 DSP 的 PAS 认证和复位 |
| 内核退出 | `NXADSP exit stage=-7 err=-5 last=6 cleanup=-7 spi=0 watchdog=6 mask=0` | 完成 AOSS load_state，TCS1 申请没有完成全部确认。看门狗进入 Retired |
| 后续阶段 | `nxadsp_start=4 nxglink_start=4 nxucsi_start=4 nxbat_start=3 nxbat_publish=0` | ADSP 未就绪。后两项由退出路径关闭，无 GLINK 或 UCSI 请求 |

`last=6` 与 `cleanup=-7` 一起将错误定位到 [vote()](../package/AdspProbe.cpp) 已设置 `nxVoteInFlight` 之后。不能据此认定电源已开、未开或已释放。没有复用 TCS1，也没有再次请求 ADSP。出口记录里的 `spi=0` 表示没有记录到被拦截的 SPI。旧版 `kern.rm8` 的 `tcs=1` 来自启动前，`rails` 行属于 WLAN。未采到本次命令状态或中断次数。

最后一次 SSH 复测仍为 `wifi st=17 err=0`，CPU 47.1°C、GPU 40.8°C，41 个测温点有效，无告警。直连电脑时仍为 CC2 受电，VBUS 存在，USB 数据角色未知，DP 未激活。未切换任何角色。原始试验记录只保留在本机 `ci-52717551011`。

## 7ecc54f 供电路径修正

对照 [Linux 6.18.66 rpmh-rsc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c) 的活动 TCS 和有限读回等待，以及同布局的 [Pakala DRV2 寄存器定义](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/SocPkg/Pakala/Library/RpmhTargetLib/hal/Pakala/uefi/rsc_hal_hwio.h#L2453-L2477)。后者只作字段对照，SM8550 的实际返回值有待实测。

- 在中断中屏蔽已预留的 GIC37，保留 RSC 的 TCS1 使能至两条命令已完成、槽位已退出、仅自己的待处理位已确认并读回。恢复时核对独占注册、目标 CPU、处理函数、投递计数、挂起和活动位。不会清除 GIC pending。
- 接受完成状态 `0x10101`，仍要求本次中断和两条独立的 COMPLETED。旧完成字、未完成、重复中断、未知位或其他槽变化均不能授权清理。CONTROL 写后仅在仍为预期旧值时最多等 32 次，每次 1 微秒，不重发触发命令。未改变 LCX/LMX 档位或控制电压。
- `kern.rm8` 在首次失败时附加一行 `tcs1`，按顺序区分继承状态、编程、准备、使能、触发、等待、完成检查、退出、确认、恢复使能字、恢复 GIC。保留最后观察到的状态和写后读数，`ffffffff` 可表示未采集或无效读数。SSH 查询不会再次访问供电寄存器。

### 对照实验

以下是相同输入的内存模拟。初始 IRQ 为 1/0，等待字为 1/0/7，申请档位 7/4。两种现象都能复现实机的两个错误码，实际触发条件尚未确定。

| 屏蔽后隐藏回执 | 两条命令的状态 | f66edbc 申请与清理 | 7ecc54f 申请与释放 |
| --- | --- | --- | --- |
| 否 | 0x10100 | 通过 | 通过 |
| 是 | 0x10100 | −5 / −7 | 通过 |
| 否 | 0x10101 | −5 / −7 | 通过 |
| 是 | 0x10101 | −5 / −7 | 通过 |

Windows 本地回归 181 项通过，手机上以普通用户在临时目录运行状态导出、GIC 分发和供电流程的 ARM64 UBSan 模拟，三组均通过。手机未加载这些新内核逻辑。下次正常更新后可先从上一轮日志仅提取匹配该错误的 `votes` 数值，再用新内核单次启动。只有收到非 fatal 的 SMP2P READY 才继续 GLINK 和 UCSI。

## 3b03ab7 真机验证结果

2026-12-30，启动 [3b03ab7 在线版](nx729j-build.md)。**在 PDC6 使能关闭、GIC518 屏蔽的条件下，SPI486 通过一次写入和三次独立读回。** 原先全 1 的配置字可以改变目标位。该结论仅限这台 NX729J 本次启动。未触发看门狗，也没有验证中断投递、跨重启保持或共享窗口的独占权。

| 缓存代次 | 实机操作及读数 | 结论 |
| --- | --- | --- |
| 4 | `claim/parent/pin/spi=0/0/0/0 start=1`，`type_bits=4 enable_bit=0 wdog=60 spi_error=ones` | 四项试验均未自动执行 |
| 6 | `claim=2 ipcc=61 ipcc_ack=explicit ipcc_held=1` | IPCC 预留成功 |
| 7 | `parent=2 start=4 wdog=71 type_bits=4 spi_ones=3/7` | GIC518 保持屏蔽，本次启动禁止开启 DSP |
| 8、10 | `pin=2 type_bits=6 spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none` | 主窗触发方式已改，第二窗仍全 1 |
| 11、14、15 | `spi=2 spi486=edge spi_ones=2/7 layout=1 bank_idle=1 guard=1 missing=0 block=none` | 三次新采样均符合写后条件，`enable_bit=0 change=0 veto=0` |

本次复核了 HyperOS 4 包的七份基础树和 A17 驱动。PDC 第二段在普通 MMIO 资源内，未声明 `qcom,scm-spi-cfg`，与同平台 [Kalama 设备树](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8550/blob/0241347436d48df011e2a6f6fe2d8740c26a379c/kernel_platform/qcom/proprietary/devicetree/qcom/kalama.dtsi#L1251-L1260)一致。读回通过表示驱动核对过完整的 `0xffffffbf`，未清 pending，未切换供电或 USB 角色。USB 直连保持 CC2 受电，Wi-Fi 为 `st=17 err=0`。三轮均有 41 个有效测温点，均无告警。第 5 项 ADSP 缓存停留在接管 IPCC 后，父线状态使用重新采样的第 7 项。

实测的 `missing=0` 结合映射可知偏移 `+0x40` 的 32 位均为高。另一个全 1 字的具体位置未采集。[回放测试](../tests/nx729j_adsp_survey.cpp)覆盖其余五个可能位置，分别检查首读、改型、写入、延时复读和拒绝 DSP 启动。模拟值不代替实测。刷机后本机通过 86 项回归，未再次构建内核。

### 下一步

当前 `nxbat_start=4 nxbat_publish=0 ucsi=offline gen=0`。保留本轮的单次操作限制。下一阶段需在驱动中单独验证 PDC 3.0 共享使能字的所有权、受保护的使能与读回，以及真实中断发生前后的待处理位和异常退出处理。保持 GIC 屏蔽期间不能宣称已收到中断。启动路径也需处理已预留的看门狗线路，避免重复注册。待 ADSP READY、PMIC 通道和 UCSI 回包都通过后再试 Hub 或显示器。

## 3b03ab7 试验依据与流程

编译前的 `8efec2c` 对照结果为 `type_bits=6 enable_bit=0 wdog=71 spi_ones=3/7 veto=0`。开机约 38 分钟时 SSH 仍在线，`wifi st=17 err=0`，`nxbat_start=4`，`ucsi=offline gen=0`。该版本没有写 SPI486 的接口。

### 依据与限制

- `e4ed8af` 给[基础设备树检查](../scripts/nx729j-adsp-irqs.py)增加 `--a17-spi-word`。实包 7 份基础树均通过，覆盖树未应用。已核对 143 个输入的映射、同字 7 条 PDC 引用和 3 条直接 GIC 引用。温度控制器的 506、507、508 要求高电平，三者直接指向 GIC，不能据此断言它们经由 PDC。
- [模块检查](../scripts/nx729j_ramdisk.py)在指纹匹配后核对 A17 的第 2 段 MMIO 资源、锁、调用目标、位选择和读写屏障。与[同平台公开的驱动](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/irqchip/qcom-pdc.c#L114-L165)一致，选择边沿时只清目标位。驱动没有对全 1 单独报错，仍不清楚这是有效的上电状态还是访问受限。
- `2c144ff` 的 [ArmCpu 补丁](../patches/nx729j-armcpu.patch)禁止通用接口解除三条已预留中断的屏蔽。新接口持注册锁，回调前后复核 RSC 37、IPCC 261、看门狗 518 和 INTID 512–543 整组。锁只约束本机的注册操作，无法排除外部固件写入。
- `2053650` 的 [SPI486 测试](../package/NxPdcDirect.inc)只接受单独的管理员请求。不会在开机、查询缓存、保留父线或设置主窗后自动写入。仅测试第二窗中的一位，不写 PDC 使能字、清 pending、改变供电、交接 Wi-Fi 或解除中断屏蔽。

### 如何判读

1. 验收内核新增 `armcpu_nx_pdc_guard`、`nx_pdc_spi` 和 `kern.nxpdc_spi` 的注册与处理函数。按下文 `8efec2c` 的三步分别采样和读回。任何异常、掉线或不确定结果都停止，不能把写命令的旧值回显当成新状态。
2. 主窗试验返回 2 后，重新采集第 7 项。先只看 `kern.nxpdc6`。要求 `type_bits=6 enable_bit=0 wdog=71 direct=1 change=0 veto=0 spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none`。其中 `missing` 统计除目标位外的映射位中有多少为低。要求 47 条直接 SPI、96 个 GPIO、此前测得的 3 个全 1 字和全部已映射位为高。即便通过，也不能证明独占访问。
3. 严格区分已测到的 `3/7` 和模拟的具体位分布。未核实共享字的访问条件前保留只读结果。若安排独立试验，新样本有效期为 0.5–30 秒。管理员接口 `kern.nxpdc_spi` 只接受请求 1。先以只读映射检查，随后重做完整检查，锁内复核 SMEM、IPCC、主窗和第二窗。仅允许在地址 `0x1740012c` 尝试一次 `0xffffffff → 0xffffffbf`。任一写后检查失败都不重试或回写旧值。
4. 通过[电脑侧只读命令](../scripts/nx729j-live.py)的 `--hardware pdc-spi` 读取结果。0 尚未执行，1 进行中，2 屏蔽下写入及读回一致，3 写后不确定，4 写前拒绝。返回 2 时须重新采集第 7 项，预期 `spi486=edge spi_ones=2/7`。即使成功仍保持 `nxbat_start=4`，真实中断、ADSP、UCSI、Hub 和 DP 需另行验证。

| `block` | 停止原因 |
| --- | --- |
| `layout` | 七个配置字或直接输入数与试验条件不符。记录 `missing` 和 `spi_ones` |
| `bank`、`group` | 共享使能字非空，或同组中断有不可确认的归属 |
| `enabled`、`pending`、`active` | 同组中断已启用、待处理或正在服务 |
| `route`、`changed`、`veto` | 中断保留条件不成立、读回变化，或之前已否决 |

### 回归结果

本机 113 项测试通过，涵盖 ArmCpu 补丁正反应用、GIC 注册与故障注入、ADSP 资源和观察、启动控制、在线诊断及 A17 模块。手机通过 SSH 在临时目录使用 Apple Clang 21 和 UBSan 运行 sysctl、ArmCpu GIC、PDC 三组 ARM64 用户态模拟，均通过。使用模拟的寄存器和中断，未加载内核驱动。模拟覆盖只读映射失败、锁等待期间对端出现或样本过期、写入丢失、其他位变化、写后丢失屏蔽以及再次申请。

## 8efec2c 真机验证结果

2026-12-30，手机启动 [8efec2c 在线版](nx729j-build.md)，通过 SSH 在同一次启动中完成了三个独立动作。**PDC6 主窗在屏蔽状态下能改为上升沿并保持。** SPI486 所在的第二窗配置字始终返回全 1，实际中断送达仍待验证。保留本机记录 `ci-52696630792/device-trials.json`。

| 时点 | 新采样或状态回读 | 结论 |
| --- | --- | --- |
| 初始，缓存 4 | `claim/parent/pin=0/0/0 start=1`，三条线路均为 `60`，`ipcc_ack=read type_bits=4 enable_bit=0 spi_error=ones` | 启动未自动执行试验 |
| IPCC，缓存 6 | `claim=2 ipcc=61 conflict=2 unknown=0 ipcc_ack=explicit ipcc_held=1`，PDC6 不变 | AP 预留并屏蔽了 INTID 261 |
| GIC518 | `parent=2 pin=0 start=4 masked=1 wdog=71 type_bits=4 enable_bit=0` | 父线已切边沿，主窗仍为高电平 |
| 独立配置 PDC6，缓存 8 和 9 | `pin=2 type_bits=6 enable_bit=0 wdog=71`，相隔约 96 秒再次采样一致 | 本次仅写主窗引脚类型一次，未改共享使能位和第二窗 |
| 复查，缓存 11 | `claim/parent/pin=2/2/2 start=4 publish=0`，`ucsi=offline gen=0`，`wifi st=17 err=0` | 本次启动仍禁止开启 DSP。电脑直连，CC2 受电，无温度报警 |

主窗实测 `spis=47 gpios=96 direct=1`。变更前后均为 `spi_ones=3/7 smem=0 change=0 slave=absent veto=0`。没有对端活动计数和 slave-kernel 槽，无法证明 DSP 已停机。七个字中四个有非全 1 读数，因此整窗统一返回全 1 的解释不成立。目标字始终全 1，其余两个全 1 的位置未导出，不能借此推断目标字可写。

### 下一步核对 SPI486

复查用户提供的 HyperOS 4 `vendor_boot.img` 七份基础树，未应用 overlay。按 `qcom,pdc-ranges` 将已启用节点的中断映射到 SPI 480–511 后，七份结果一致。偏移 `+0x3c` 中，ADSP 的 486 和 USB 的 494、495 均要求上升沿，对应掩码 `0x0000c040`。SPMI 的 481、483，EUD 的 491 和 USB 的 497 要求高电平，对应 `0x0002080a`。这些掩码只描述静态需求，不能用来写寄存器。

下一步应在同机已绑定 ADSP 和 USB 的环境中核对实际触发配置及对应位的可读性。若能得到有效参考值，再评估 AP 的访问权限、共享字所有权和真实中断投递。主窗改型成功不能代替上述证据。当前 macOS 不再请求 DSP 启动，暂不进行 Hub 或显示器插拔测试。

### 为什么可以单独测这一条线路

[SM8550 的 OS DRV 窗口](https://github.com/torvalds/linux/commit/02f185df7dec9603)从 `0x0b220000` 开始，长 64 KiB。[主线 PDC 驱动](https://github.com/torvalds/linux/blob/d793f5346645/drivers/irqchip/qcom-pdc.c)用 `IRQ_PARAM` 的低 8 位判断哪些引脚是直接 SPI。3.0 版该寄存器位于 `+0x100c`，下一字节给出 GPIO 数。红魔设备树有 143 个映射，USB 用到 17，SM8550 的 GPIO 唤醒表最小编号是 47。手机实际读到 47 条直接 SPI 和 96 条 GPIO，与模拟输入一致。主线没有写第二窗，早期[驱动讨论](https://lore.kernel.org/linux-arm-msm/1573756521-27373-1-git-send-email-ilina@codeaurora.org/)提到固件预配置。不能据此推定本机固件已设置为边沿。

### 已执行的测试流程和停止条件

1. 在新版在线配置下确认 IPCC 和 GIC518 手动试验的结果都为 2。若为其他值就停下。只有这个组合允许在 `nxbat_start=4` 时刷新第 7 项。两个旧的动作仍各自独立，读取状态不会触发它们。
2. 管理员采集 `kern.nxprobe=7` 后读 `kern.nxpdc6`。新格式带 `masked=1 wdog=71`。检查直接 SPI 数、GPIO 数，以及第二窗七个已映射字中返回全 1 的个数。只读范围为 `+04 +1c +3c +40 +44 +4c +58`。不输出其他线路的配置位，也不能从某个邻字可读推断 SPI486 可写。
3. [SMEM 检查](../package/NxAdspActivity.h)比较 host 2 的 606、613 和 634 项。位图 1、2、4 分别代表睡眠、低功耗岛和 Q6 负载时间戳。还要检查第 443 项的唯一 `slave-kernel` 槽、版本、重启标志及数值。增长、回退、格式错误和非零对端状态会阻止试写。计数不动或项目缺失无法证明停机。正式启动在 Wi-Fi 资源交接前记录基线，直至 DSP 认证前仍会复查。
4. 只有 `direct=1 type_bits=4 enable_bit=0 veto=0` 且采样过去 0.5 至 30 秒时，才考虑独立的管理员请求 `kern.nxpdc_pin=1`。[实现](../package/NxPdcDirect.inc)会重新核对三条中断、IPCC、共享内存和两个窗口。唯一写入目标为主窗 `0x0b220128`，尝试将高电平 4 改成上升沿 6。禁止改写共享使能字和第二窗，禁止清除待处理中断。读回失败后不重试，不触发 DSP 供电和复位。
5. [电脑侧只读检查](../scripts/nx729j-live.py)支持 `--hardware pdc-pin`。0 表示未写入，1 正执行，2 读回一致且仍屏蔽，3 写入后结果不确定。之后再刷新第 7 项核对当前值。即使是 2，本次启动仍禁用 DSP，不能当作中断已实际送达。启动流程仍拒绝无法确认的 SPI486。连接 Hub 和显示器要等 ADSP READY、PMIC 通道和 UCSI 读取均通过之后。

### 验证范围

构建前的 177 项驱动和工具回归、3 项 ramdisk 检查、27 项接线及硬件工具测试均通过。另有 4244 条 ADSP 核心 C 断言。SSH 在手机临时目录用 Apple Clang 和 UBSan 复跑 11 组用户态测试，含 226 条 QRTR 检查和 58 个独立 SMEM 读取扰动。上面的实机表格单独记录刷入后的硬件验证。

刷机后仅在本地源码中修正 [PDC6 试验](../package/NxPdcDirect.inc) 在映射或最后一次线路核验失败后可能重新获得写入资格的问题。旧版在三种启动配置的故障模拟中均复现了该问题，本次实机没有发生采样失败。[回归](../tests/nx729j_adsp_survey.cpp) 覆盖另外两字全 1 的 15 种组合和映射、线路异常后的再次请求。16 项 ADSP、82 项在线诊断工具、6 项电池测试均通过。该修正未编入手机当前的 8efec2c。

## 70fd20c 真机结论

2026-12-30，手机运行 `70fd20c` 在线版，SSH 实测接管了 APSS 的中断与确认方式。**GIC 父线改成边沿后，第二段 SPI486 所在的 32 位配置字仍全 1。** 在这次初始状态下，仅配置 GIC 不足以让该字反映边沿。没有验证看门狗事件实际到达，也没有改写 PDC6 或共享 SPI 字。

| 阶段 | 实机读数 | 结论 |
| --- | --- | --- |
| 启动 | `nxipcc_claim=0 nxpdc_parent=0 nxbat_start=1`，线路均为 `60`，`ipcc_ack=read` | 没有自动接管，和上版基线相同 |
| 手动接管 IPCC 一次 | `nxipcc_claim=2`，两次重新采样都得到 `rsc=60 ipcc=61 wdog=60 conflict=2 unknown=0 ipcc_ack=explicit ipcc_held=1` | 标志中的 2 对应本驱动预留且保持屏蔽的 INTID 261。此时未验证 DSP 消息收发 |
| 父线试验前 | `version=30000 type_bits=4 enable_bit=0 wdog=60 spi_level=na spi_error=ones` | 接管 IPCC 未改变 PDC6 配置 |
| 手动试验父线一次 | `nxpdc_parent=2 nxbat_start=4 nxbat_publish=0`，`ucsi=offline gen=0` | GIC 已切为上升沿并保持屏蔽，SPI 配置字未变。按照试验设计，直到重启都不能启动 ADSP |

之后的 `nxadsp` 与 `nxpdc6` 仍是父线试验之前的缓存。请以 `nxpdc_parent` 的本轮结果为准。全 1 的原因仍未确定，不能按可写的复位默认值处理。下一步需要核对 A17 对该窗的访问权限，并与同机 Linux 的实际中断配置对照。Wi-Fi 仍为 `st=17 err=0`，USB-C 仍为 CC2 受电。

板级 UEFI 的 `MemoryMapLib.c` 把 `0x17000000` 起的 32 MiB 标为 `APSS_HM`。红魔设备树给 RIMPS 的首段为 `0x17400000 + 0x10`，给 PDC 的第二段为 `0x174000f0 + 0x64`。二者同页但互不重叠。RIMPS 的可读性不能证明 SPI 配置字可访问。A17 的 `qcom-pdc.ko` 明确使用 GIC-SPI 编号，但现有资料未提供该字的有效位掩码或复位值。

## 100eb67 在线版基线

2026-12-30，手机已运行 `100eb67` 在线版。SSH 三轮读到相同结果。PDC 主窗有效，第二段 SPI486 配置字连续返回全 1。这解释了上一版的 I/O 错误，无法由此判断全部线路确为电平还是配置字受限。看门狗的主窗类型为 4、使能为 0，单独这一项已足以阻止启动。另外，APSS IPCC 继承了读后清除模式。当前 ADSP、[UCSI](nx729j-typec.md) 和依赖它们的电量、传感器服务均未上线。

```text
ADSP rsc=60 ipcc=60 wdog=60 conflict=0 unknown=0 pdc6=unchecked drv2=-9 issues=5 irq=1/0 wait=1/0/7 commands=16 xo=unknown ipcc_ack=read applied=0
PDC6 version=30000 type_bits=4 enable_bit=0 wdog=60 spi_level=na spi_error=ones applied=0
```

手动启动一次返回非零，未获得确切 errno，`nxbat_start` 仍为 1。在线配置的资源表已从 `bcm=70070000` 变为 `bcm=00000000`。三种带宽预览分别为 1、2、3 批，均为 `applied=0`。Wi-Fi 交接代码允许邻居已持有的 `wait=1/0/7`，尚未执行实际交接。GIC 初始化会先禁用 SPI，当前 `60` 只能证明观察时没有注册、使能、活动或待处理中断。

## 已加入源码的分步验证

下列功能已编入 [70fd20c 在线版](nx729j-build.md) 并完成上面的实机验证。手机的 Apple Clang 21 另已运行包含这两条新路径的用户态模拟。两项都没有开机自动写入，不能通过读缓存触发。

1. `bb97ff7` 加入独立的管理员请求 `kern.nxipcc_claim=1`。仅限在线版等待启动时，预留并屏蔽 INTID 261。验证三条线路、CONFIG、触摸供电和系统唤醒状态后，按 Linux 的方式只清 CONFIG 第 0 位。原本已显式确认时不写。不读 RECV_ID，不给 DSP 上电。预留成功后再采第 5 项，应见 `ipcc=61 conflict=2 ipcc_ack=explicit ipcc_held=1`，其余线路仍空闲。第 5 项旧缓存不会自动刷新。完整启动仍需单独检查 PDC6、陈旧消息和其他中断。
2. `6813d02` 加入单独的管理员请求 `kern.nxpdc_parent=1`，仅限上一步成功后，主窗仍为 3.0.0、类型 4、未使能，第二段完整字仍为全 1，且父线为静默的启动核 Group 1 电平线路。实际动作是预留 INTID 518 并将 GIC 父线设为上升沿，保持屏蔽。在前后各采两份完整快照。绝不写入 PDC 或第二段 SPI 字，也不清除待处理中断。开始预留后本次开机将禁止启动 DSP，`nxbat_start` 变为 4。
3. `e36f46e` 覆盖了 GIC 已开始配置、处理程序尚未注册就失败的情形。此时同样隔离到重启。任何接管状态都不能证明外部固件已放弃整个控制器。手机 A17 的 7 份基础设备树未提供可供 PAS 驱动检查运行状态的第二段 ADSP 资源，在 29 份覆盖树中也未找到补充该资源的目标。未使用 PAS 关停命令探测归属。

| [电脑侧只读参数](../scripts/nx729j-live.py) | 读取的结果 |
| --- | --- |
| `--hardware ipcc` | 0 尚未接管，1 正在执行，2 试验成功且当时已屏蔽，3 失败隔离。该值记录历史结果。 |
| `--hardware pdc-parent` | 0 空闲，1 正在执行，2 仍全 1，3 仅 SPI486 对应位从 1 变 0，4 预留失败或读数异常。3 仍需验证实际中断到达。 |

## 旧版基线

2026-12-30 刷写前，`9def95e` 使用 `adsp=0`、`usb=0`、`wifi=5`。SSH 读取 `kern.nxbat_start` 和 `kern.nxbat_publish` 均为 0，`kern.nxucsi` 为 `offline gen=0 version=0000`。当时三条线路和 DRV2 与本次相同，单独读取 PDC6 仅返回 I/O 错误，未留下有效缓存。

## 100eb67 的在线通信检查

本次合并新增了三个检查点。带 `--battery online` 的镜像中，`kern.nxbat_start` 为 1 仅表示等待管理员发起请求。下表记录的是实机内核 `100eb67` 的行为。

| 环节 | 旧行为和复现方法 | 新行为 |
| --- | --- | --- |
| [AP 与 LPASS 共享内存](../package/QcomSmem.c) | 缓存端条目损坏时，分配器把查询错误当成未分配，仍可能往上增长。 | 在硬件互斥锁内，只有明确缺失才能分配。检查两端边界、分区标识、长度、填充和所查 ID 的重复项。写入前和公布新边界前再次核对。兼容 340 字节的 SMP2P 记录。 |
| [Wi-Fi 资源交接](../package/NxWcnDrv2.h) | 固件读取期间相邻槽位变化后即使连续两次读数一致，仍可能和交接时不同。 | 保存持锁交接时的版本、容量、中断使能和相邻等待掩码。在写入 SMP2P 前、注册中断期间、每轮申请和释放资源前核对。未交接的隔离模式保持原样。 |
| [IPCC 接收](../package/AdspProbe.cpp) | 若继承读后清除模式，读到其他客户的通知时已经清除，接着写清除寄存器还可能误清同一来源的新通知。 | 单独读取 CONFIG。在线接管前、中断注册和使能时、读取消息编号前后均验证显式确认模式。模式不适用时停止，不改共享 CONFIG。 |

### 从桌面判断 IPCC 和 PDC6

在手动在线配置下，管理员发起一次 `kern.nxprobe=5` 后读 `kern.nxadsp`。仅当 IPCC 父线可见且未占用时才会额外只读映射 APSS IPCC，连续读取两次偏移 `0x08` 的 CONFIG，不读取可能带有清除副作用的 `RECV_ID`。日常配置沿用旧格式。用 `kern.nxcache` 对照代数和第 5 项年龄。之后单独采集第 7 项 PDC6，和下表一起判断。

| 第 5 项字段 | 处理 |
| --- | --- |
| `ipcc_ack=explicit` | CONFIG 位 0 为 0。表示接收确认方式匹配，仍需核对第 7 项和资源归属。 |
| `ipcc_ack=read` | 读取会清除通知。不得读取消息编号或在共享帧上尝试切换模式。 |
| `ipcc_ack=na` | 未能映射或读数全 1。没有建立可靠的确认方式。 |
| 无此字段或返回忙 | 核对启动配置、IPCC 中断是否已占用、缓存时间和采样期间的休眠状态。 |

[Linux 6.18.66 的 IPCC 驱动](https://github.com/gregkh/linux/blob/v6.18.66/drivers/mailbox/qcom-ipcc.c#L303-L316)在接管 APSS 帧时会清除读后自动确认位。红魔 A17 的 `qcom_ipcc.ko` 在接收时读取 `0x10` 后显式写 `0x1c`，未确认交接时 CONFIG 的实际值。该帧还连接其他子系统，GIC 上的独立注册不能证明可改写整个 IPCC 帧。ADSP 的 READY 经 IPCC 的 SMP2P 通知和共享内存传递，PDC6 负责看门狗。两个中断的作用不同。

[C 测试](../package/tests/qcom_adsp_host.c)在加入损坏目录场景时重现了旧版错误，修复后共 4244 条检查通过。[资源与中断测试](../tests/nx729j_adsp_power.cpp)包含 8 组合法交接、7 种变化各 4 个时点、读后清除模式、未知 ID、注册后变化、同一 ID 连续 33 次等场景。[在线测试](../tests/nx729j_adsp_survey.cpp)还确认 IPCC 模式不兼容时不会接管 Wi-Fi。

## 进入 PDC 检查前的时钟域误判

这台手机的 `kern.nxbat_plan` 为 `xo=3 lcx=7/7 lmx=4/4 applied=0 bcm=70070000`。旧代码把 LP0 和 ACV 的域号 10 和 12 当成超限，手动请求会在触及 PDC6 之前因资源无效而终止。对照 Linux 6.18.66 的 [icc-rpmh.h](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/icc-rpmh.h) 与 [bcm-voter.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/bcm-voter.c#L157-L193)，VCD 是 8 位分组标签，批次数组容量不限制标签的数值。

| 实机资源顺序 | LP0 | SH0 | MC0 | ACV | CE0 | SN3 | SN0 | SH1 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 峰值 Y | 16383 | 16383 | 16383 | 8 | 16383 | 16383 | 16383 | 1 |
| VCD | 10 | 1 | 0 | 12 | 6 | 3 | 3 | 1 |

[ADSP 资源检查](../package/AdspProbe.cpp)现在单独识别这组完整标签。八项必须通过地址唯一性、布局、掩码和比例检查。还需从同一份表成功编码 LPASS、SCM 和两者的组合，实机预览分别为 1、2、3 批。此时新版应报告 `bcm=00000000`。无线驱动沿用原解析规则。三种计划都保持 `baseline=unknown applied=0`，不能据此撤销其他设备的请求。

[资源测试](../tests/nx729j_adsp_inventory.cpp)逐一替换 8 项中每项的其他 255 个编号，另测 40 个异常字段和别名组合。[启动测试](../tests/nx729j_adsp_survey.cpp)使用实机域标签和模拟寄存器，在旧横屏、原生横屏和保留桌面功能的两项菜单下都能到达 PDC6。模拟类型 4 和使能 0 时，仍在接管无线资源前退出。

## PAS 启动后的就绪通知

主机先重现 SMP2P 通知早于 READY 更新、随后没有第二条通知的超时。新逻辑只在 PAS 已成功、收到过对应 SMP2P 中断且已协商和固定槽位后，在原有 5 秒期限内安排一次至多 5 毫秒的短等待。复核同一 SMEM 地址、头部、对端、槽位及两次一致的状态后，仍由原处理函数判断 READY 和 fatal。没有中断、槽位改变、通道暂停或看门狗故障时不会靠超时进入运行。交接时若出现中断冲突，进入 READY 和建立 GLINK 前均会复核。此时序尚未在手机观察到。

## 红魔 A17 与 Linux 对照

- 用 [IRQ 核对脚本](../scripts/nx729j-adsp-irqs.py) 检查新版 HyperOS 4 移植包的 `vendor_boot.img`。7 份基础设备树都将 ADSP 看门狗接到上升沿 PDC6。范围起点为 SPI 480，对应 SPI 486、GIC INTID 518。
- [设备树与模块核对](../scripts/nx729j-io-wiring.py)检查了 29 份覆盖树中的目标条目和基础树。PDC 两段资源为 `0x0b220000 + 0x30000` 和 `0x174000f0 + 0x64`。未见目标覆盖树改变该路径，基础树没有 `qcom,scm-spi-cfg`。脚本没有实际应用覆盖树。
- 在内存中核对 [A17 模块指纹](../scripts/nx729j_ramdisk.py) 后检查 `qcom-pdc.ko`。模块的 `qcom_pdc_init` 取资源序号 1，无上述属性时使用 MMIO。`qcom_pdc_gic_set_type` 将父级 INTID 减 32 后按 32 个 SPI 为一组。SPI 486 的字节偏移为 `0x3c`，实际位置是 `0x1740012c` 的第 6 位。上升沿要求该位为 0。
- [Linux 6.18.66 qcom-pdc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/irqchip/qcom-pdc.c) 可核对主窗的版本偏移 `0x1000`、引脚配置偏移 `0x128` 和旧版使能字偏移 `0x10`。3.2 起使能改看引脚配置位 3。第二处的具体处理依据上述 A17 模块。

## 如何判断 PDC6 的手动采样

在桌面、触控供电就绪、DSP 关闭时，可按已有 SSH 流程显式请求一次 `kern.nxprobe=7`，读取同一轮 `kern.nxpdc6`。读取缓存本身不会触发硬件访问。本机三轮均为 `spi_error=ones`。

| 结果 | 可确定的范围 |
| --- | --- |
| `error=pdc_map` | 主窗未能建立完整映射。 |
| `error=version_ones` | 版本连续两次全 1。停止后续访问。 |
| `error=config_ones`、`error=bank_ones` | 主窗引脚配置或旧版共享使能字稳定返回全 1。 |
| `error=reserved` | 主窗类型位为保留编码 1、3 或 5。 |
| `spi_level=na spi_error=map` | 主窗和中断前后稳定，第二处映射未建立。 |
| `spi_level=na spi_error=ones` | 主窗和中断前后稳定，第二处连续两次全 1，不能推定触发方式。 |
| `spi_level=0` 或 `1` | 正常格式不变。0 表示边沿位读为 0，仍需排除受限访问读零。1 表示电平模式。 |

[手动查询](../package/NxAdspAudit.inc) 仅在三条 IRQ 的标志和路由前后一致时发布记录。看门狗被占用、读取变化、休眠或供电失效时返回忙，丢弃旧记录。第二处异常时不发布 `v30_reset`。所有记录均为 `applied=0`。

[启动检查](../package/AdspProbe.cpp) 独立重新读取，拒绝所有部分结果。即使第二处能确认边沿，旧读数的类型 4、使能 0 仍不能启动。共享资源归属和中断交接还需分别核对。

## PDC 3.0 接管条件

对旧读数，手动检查可以继续读取 SPI 字。启动路径在类型 4 或未使能时就会拒绝，不需要读取 SPI 字。只有配置字恰为 6 且使能位为 1 才在启动检查中核对 SPI，映射失败、前后变化、全 1 或电平模式都无法通过。手动结果中的 `v30_reset=1` 只描述主窗的候选状态，不能证明已经取得配置权限。

核对 A17 模块时，`qcom_pdc_gic_enable` 在自旋锁下读改写偏移 `0x10` 的共享使能字，然后使能父中断。类型变更还涉及第二处共享字和父级待处理中断。Linux 的 PDC 驱动持有自己的锁，切换触发方式时可能清除其产生的边沿。现有 [ArmCpu 接口](../patches/nx729j-armcpu.patch) 仅管理 GIC 线路，[红魔按键路径](../package/ButtonProbe.cpp) 已排除旧平板的 PDC1 写入。这些条件无法证明拥有整个共享字，也无法证明待处理边沿可以安全清除。没有发现读不到第二处时可用的同机替代路径。

[PDC3 交接模型](../package/NxPdc3.h) 仅由[主机测试](../tests/nx729j_adsp_watchdog.cpp)实例化。修正了 SPI 读取期间权限失效、DSP 恢复运行或父中断撤销屏蔽后仍可能继续访问的问题。现在每次读取前后都检查，单次接管或释放期间还要求完整 SPI 字稳定。两次独立操作之间允许其他引脚变化。故障注入已重现旧逻辑失效，修正后看门狗、映射、观察及电源四项回归通过。模型未接入真机，没有新增硬件访问。

主机还复现了一处版本判断遗漏。原先 `0x30001` 至 `0x300ff` 通过版本检查后会跳过只针对 `0x30000` 的 SPI 核对。现已逐个测试这 255 个修订号，未经核实的 3.0 修订仍可读主窗，启动时返回不支持。此项不解释手机之前的 I/O 错误。新版实测时应先对比 `kern.nxcache` 的序号和第 7 项记录时间，避免把过期记录当成新结果。

## DRV2 等待掩码与 ADSP 事务

单独的 `drv2=-9` 表示至少一个等待掩码非零。若同时读到 `issues=5 wait=1/0/7` 和 `irq=1/0` 或 `3/0`，说明 TCS0 和 TCS2 留有等待掩码，TCS1 的等待掩码为零。Wi-Fi 在槽 0 发一条请求，触控在槽 2 发三条请求。[请求构造及结束代码](../package/QcomRpmh.c) 可以解释保留值 1 和 7。[无线交接](../package/WifiProbe.cpp) 还核对控制、使能、中断、设备状态与锁。不能从 −9 单独判定失败或允许交接，也不应清除相邻槽位。

同机 Linux 的 `sm8550.dtsi` 和红魔 A17 都选 DRV2、TCS 偏移 `0xd00`、SPI 5，活动槽排在最前，共三组。A17 的 7 份基础树在 `drv@2/channel@0` 都给出 `qcom,tcs-config = <2 3 0 2 1 2 3 0 4 1>`。[ADSP 设备树检查](../scripts/nx729j-adsp-irqs.py) 现已核对这项分配，避免只检查容量就认定槽位次序。Linux 的 [rpmh-rsc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c) 以锁和使用位图管理活动槽，按先撤销触发、再清除活动模式的顺序收尾。

修正了 [ADSP 请求](../package/AdspProbe.cpp) 的一个独立问题。旧逻辑双读了三组槽，却只把相邻两组的内容和中断纳入阶段检查。若 TCS1 在单次检查后变化，双读得到相同的异常值也可能继续。现在用已有的七次双读核对 TCS1 的等待、控制、状态及命令使能。写入之前必须空闲，触发前和完成后必须保留两条命令，确认中断前必须已撤销请求。没有新增读取或写入，不能替代资源独占交接。

## 主机回归

使用本地 A17 的 `modem.img` 和独立 Zig 缓存，15 项 ADSP 测试、18 项接线测试均通过。接线测试的 USB3 项在指定已核对指纹的 `QcomQmpUsb3.h` 后单独补跑通过。两份 ROM 核对脚本也已通过。

[电源事务测试](../tests/nx729j_adsp_power.cpp) 先重现旧逻辑遗漏，再对四个 TCS1 字段分别在七次检查的第一遍和第二遍注入变化。56 种情形都要求检查失败后不再写入，包括不得确认归属不明的中断。

[模拟映射](../tests/nx729j_adsp_pdc_map.cpp) 在 4 KiB 和 16 KiB 页上使用生产代码校验非对齐资源的页内偏移、短映射拒绝与释放。[观测和启动测试](../tests/nx729j_adsp_survey.cpp) 覆盖两窗故障、主窗复核、IRQ 变化、无效编码、输出截断和启动拒绝。对 v3.0 正常读数与 SPI 全 1 两种情形，分别在每个 IRQ 或 MMIO 读取点注入休眠以及触控供电丢失。
