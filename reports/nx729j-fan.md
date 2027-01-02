# NX729J 风扇控制和测速

## 2027-01-01 真机复核

`d0eb069` 成功读取了 LPG3、PM8550 GPIO9 和 L16B，与下方 `9def95e` 的数值一致。GPIO174 仍归 EGPIO。LPG3 未开启，GPIO9 未匹配 PWM 路由，共用 L16B 的请求值为 2800 mV，未就绪。该数值是请求值，不能代替实测电压。没有修改引脚、供电或转速。当前不能确认风扇转动或读取 RPM。

## 2026-12-30 分阶段镜像

同一次开机的 e495789 仅读到 GPIO174 归 EGPIO，配置前后均为 0x801。LPG 状态为 −9，PWM 使能、占空比和转速均未知。下方 9def95e 的电源和引脚值属于那个版本的一次采样，不能代替当前读数。

本地修改给分阶段配置补了[接管 IPCC 前的读取](../package/NxAdcBridge.inc)。在音频关闭、系统未休眠、触控和无线资源可用时，按 LPG3、PM8550 GPIO9、L16B 顺序取样。前一级失败即止。已在手机普通用户进程模拟 62 个读取位置分别失去许可，以及超时后保持保护的情况。尚未装入手机内核，未启转风扇、接管测速脚或调压。

## 日常版历史读数

真机 `9def95e` 已读到测速脚、LPG3、GPIO9 和 L16B。风扇尚未接通调速。底层未取得测速脚，供电请求与另一负载存在冲突，当前保持只读。

```text
FAN st=egpio cfg=00000801 end=00000801 level=na pwm_en=0 rpm=na lpg=2 kind=130b duty_bp=na period_ns=na enable=00 pmgpio9=2 subtype=13 ctrl=00/00/04/00/00/01/80 func1=0 route_match=0 l16b=2 ldo_sub=93 status=03 en_ctl=00 request_mv=2800 ready=0 shared=1 applied=0
```

| 资源 | 本次确认 |
| --- | --- |
| LPG3 | 子类型 130b，控制字 00，PWM 输出停用。后续校验采用 130b 的时钟和分辨率。 |
| PM8550 GPIO9 | 主使能位已设，但方向为输入，功能为普通 GPIO。驱动强度寄存器 01 与目标相符，缺少输出方向和 FUNC1。 |
| L16B | 选择器请求 2800 mV，软件使能为 0，未就绪。不能推断实际电压。 |
| TLMM GPIO174 | 与 `bd4cf97` 一致，配置 0x801 为 EGPIO，未读电平、未申请中断，实际转速未知。 |

[NxFanSense.h](../package/NxFanSense.h) 读取 GPIO174 的配置，在归属和配置符合要求时读取输入电平，再复核配置。早期实机记录的 `cfg=001` 只保留低十位，无法判断引脚归属。新版保留完整的 `cfg` 和 `end`。两次值一致且为 `000001c3` 或 `000019c3` 时，才确认 TLMM 输入、上拉、16 mA 设置并报告电平。两次配置不同、外部 EGPIO 控制、强上拉或其他未知配置均报告 `level=na`。参见 [SM8550 引脚定义](https://github.com/torvalds/linux/blob/v6.18/drivers/pinctrl/qcom/pinctrl-sm8550.c)和 [EGPIO 归属](https://github.com/torvalds/linux/blob/v6.18/drivers/pinctrl/qcom/pinctrl-msm.c)。

## PM8550 风扇 PWM

同机 [Linux 风扇接线](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L70-L81)使用 LPG3 定时器、PM8550 GPIO9 输出和 TLMM GPIO174 测速。前两项均可在不接管测速脚的前提下查看配置。LPG3 读取成功后才通过 EE0 单独确认 GPIO9 的身份和配置。使用 [LV/MV GPIO 寄存器布局](https://github.com/torvalds/linux/blob/v6.18/drivers/pinctrl/qcom/pinctrl-spmi-gpio.c#L29-L129)，要求 PM8550 型号 5149、PPID 190、类型 10、子类型 10 至 13（十六进制）。两次读取 0x40 至 0x46 必须一致。仅报告配置，`func1=1` 不代表电机正在转动。A17 DTBO14 片段 0 及同机 Linux 均要求 GPIO9 为 FUNC1、推挽、输出高、禁用输入、VIN0，驱动强度的设备树编码 3 在 [Linux 驱动](https://github.com/gregkh/linux/blob/v6.18.66/drivers/pinctrl/qcom/pinctrl-spmi-gpio.c#L542-L554) 中对应寄存器 1。

HyperOS4 的 7 份基础设备树均将 L16B 描述为 2.800 V。I²C 0x988000 的 `nq@64` 引用该电源，RTC6226 的供电范围上下限均为 2.800 V。第 14 项 DTBO 的片段 68 放宽上限，片段 69 给风扇请求 3.312 V。只读解包同一 ROM 的 `super.img` 后，`vendor_dlkm_a/lib/modules/modules.load` 同时包含 `pwm-qti-lpg.ko`、`soc_fan.ko`、`max31760_fan.ko` 和 `radio-i2c-rtc6226-qca.ko`。后者确有设置电压及申请电源的路径。模块清单无法证明实物装配、探测成功或负载正在工作。确认共享负载与供电归属前不升压，也不把 OCP 通知的 PPID 当作调压寄存器地址。

### L16B 只读核对

本地新版 A17 的 7 份基础树中，RTC6226 的 `vdd-supply` 均为 phandle 764，对应 `regulator-pm-humu-l16`。同一节点同时有 `L16B` 和 `pm_humu_l16` 两个符号，父节点资源名为 `ldob16`。RTC6226 及上级 I²C 节点在基础树中均处于启用状态，DTBO14 片段 68 只提高该轨上限，未改收音机的额定范围。VIO 均为 L15B 1.8 V，VDD 为 L16B 2.8 V。其 fmint-gpio 引用 TLMM GPIO15，位于与 FSA4480 相同的 I²C 控制器上。DTBO14 片段 70 给 AW22xxx 灯效控制器也指定 TLMM GPIO15 中断，复位为 GPIO14。原机可能存在不同装配选项，仅凭引脚重叠不足以排除收音机。GPIO15 不申请、不改中断配置，L15B 与无线共用，不操作。

原厂包的第 14 项 DTBO 在片段 13 将 `periph-1d0-supply` 关联到 `L16B`。7 份基础树中它和片段 69 使用的 `pm_humu_l16` 都是同一个 `ldob16` 节点。高通 [OCP 记录解析](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/regulator/qti-ocp-notifier.c#L140-L149)给出 SID 1、PID d0。[Humu 外设表](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/pmic_devices/common/src/periph_bitmap.h#L51-L56)也列出了该页。离线校验器会检查 L5B、L15B、L16B 的引用和别名。PPID 只用于寻找 SPMI 观察通道，与 RPMh 请求地址分开。

仅当手动风扇查询已成功读取 LPG3 和 GPIO9 时，才双读 PM8550 型号与 L16B 外设类型。仅接受[统一寄存器布局的 MV PLDO](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/pmic_devices/common/src/hw_module_type.h#L302-L357)。每轮在请求值 0x40/41 的两侧检查 STATUS 和 EN_CTL，并复核 APID 归属。使用 [Linux PM8550 PLDO 范围](https://github.com/gregkh/linux/blob/v6.18.66/drivers/regulator/qcom-rpmh-regulator.c#L708-L714)校验 1504–3544 mV、每档 8 mV。未配置的零值仅允许出现在关断状态。

`l16b=2` 表示两个快照一致。`request_mv` 是选择器的请求，无法据此确认实际电压或请求方。`ready=1` 只表示就绪位与软件使能同时置位，且未见状态冲突。掉电、过流、硬件接管和读数变化都不能据此确认电机运行。始终保留 `shared=1 applied=0`。采样超时后不再重发。

### 五档控制

在[同机 Linux 的 cpu0-thermal](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L170-L229)中，CPU0 对应 TSENS1 的 1 号传感器。原来显示的 `cpu0_2` 是三颗核心的最高温，不能代替它。新源码的温度采样额外保留 CPU0，读取缓存的命令仍为 `sysctl -n kern.nxtemp`。温度单位是 0.1°C。缺失时输出 `cpu0=na fan_curve=na applied=0`，不使用其他核心估算。

| 风扇档位 | 升档温度 | 降档温度 | Linux PWM 值 |
| --- | --- | --- | --- |
| 1 | ≥48°C | <45°C | 51 |
| 2 | ≥58°C | <55°C | 102 |
| 3 | ≥68°C | <65°C | 153 |
| 4 | ≥78°C | <75°C | 204 |
| 5 | ≥85°C | <82°C | 255 |

按 [Linux 热管理回差判断](https://github.com/gregkh/linux/blob/v6.18.66/drivers/thermal/thermal_core.c#L554-L588)，在降档阈值处保留原档。一次手动读取没有连续的温度历史，因此 `cpu0=551 fan_curve=1/2 applied=0` 表示 CPU0 为 55.1°C 时，依前一档可能选 1 或 2。预览不触发风扇、电压、引脚或中断操作。主机测试遍历 −40 至 150°C 的所有十分度与六种初始状态。真实启动、失速保护和测速仍待确认。

[控制器](../package/NxFanPwm.h)按原机运行周期请求 40000 ns 和每档 8000 ns 占空时间。[测试](../tests/nx729j_fan_pwm.cpp)独立遍历 Linux 6.18.66 的时钟、分辨率和预分频组合，得到以下候选。实际以硬件子类型和回读为准。

| PM8550 定时器 | 时钟 | 分频 | 寄存器 41 / 42 | 周期 ns | 一至五档计数 |
| --- | --- | --- | --- | --- | --- |
| 130b | 19.2 MHz | 3 × 4 | 03 / 22 | 39375 | 12、25、38、51、63 |
| 130c | 76.8 MHz | 3 × 1 | 24 / 20 | 39961 | 204、409、614、819、1023 |

在电源、引脚、EE0 和通道均明确归属的条件下，控制器申请独占且已获准的固定电压，等待 10 ms，切换 PWM，按硬件要求重写占空值并同步，随后读回。关停时先释放自己的供电请求。拒绝接管已使能的通道。失去归属、读写失败或状态不符时停止，禁止自动重试。电源后端未获验证，实机仍只观察，不开放用户写入口。

实机读到的停用字 `00` 暴露了控制模型的一处问题。原逻辑继承位 5，会生成 `84`。现在依据 [Linux lpg_apply_control](https://github.com/gregkh/linux/blob/v6.18.66/drivers/leds/rgb/leds-qcom-lpg.c#L697-L725) 在工作态显式使用 `a4`，包括输出、缓冲控制和直通 PWM。等待供电稳定后复核外设型号和停用状态，切换期间核对 0x43 位 5，同步后清除此位。正常停机恢复原使能和类型控制。以上改动仅在主机模拟中运行。

新版缓存 `timer_match` 表示时钟、分频和计数与候选档位一致。`route_match` 另外检查 GPIO9 输出高、反相位和低驱动强度。二者都不能证明风扇已转。测速支持在校准后选择 2 或 3 脉冲，尚未选择任何默认值。

[手动入口](../package/NxTsens.h)已接入[独立观察通道](../package/WifiProbe.cpp)。仅在 ADSP 关闭、无线和触摸初始化完成、系统处于允许的开机配置时运行。使用 EE0 共用互斥，在 observer 命令寄存器发出逐字节 EXT_READL 请求，不映射 PMIC 写通道。读缓存不会重新采样。

1. 按 [PM8550 设备树](https://github.com/torvalds/linux/blob/v6.18/arch/arm64/boot/dts/qcom/pm8550.dtsi)、[型号表](https://github.com/torvalds/linux/blob/v6.18/drivers/soc/qcom/socinfo.c)和本地 BOOT.MXF.2.5.1 的 `hw_module_type.h`，验证 SID 1 的 REVID 为 `5149`，LPG3 为 `130b` 或 `130c`。其他型号在读取控制字前停止。
2. 只读 `0xeb46`。位 7 表示控制器输出使能。仅当选择直接 PWM 且输出已启用时，读取 `0xeb41/42/44/45`，再核对使能。按 [Linux 的 lpg_pwm_get_state](https://github.com/torvalds/linux/blob/v6.18/drivers/leds/rgb/leds-qcom-lpg.c#L1258-L1312)计算配置周期和占空比。同步、测试、锁存、清除和中断寄存器均不访问。
3. 两轮完整读取一致且通道和归属不变时，`lpg=2`。输出停用或使用其他波形源时，时序字段为 `na`。直接 PWM 的 `duty_bp` 为万分比，`period_ns` 为纳秒。二者均为寄存器配置，无法证明引脚输出、电机供电或实际转速。

失败时 `pwm_en`、`duty_bp` 和 `period_ns` 均为 `na`。状态 −1 到 −9 依次表示布局不符、映射失败、超时、访问失败、型号不符、参数无效、读取变化、通道忙、启动配置不匹配。超时后与 USB 和充电查询共用的观察通道会停用至重启，避免迟到的应答污染下一次采样。

电脑端可用 [SSH 工具](../scripts/nx729j-live.py) 的 `--hardware fan` 只读最近的 `kern.nxfan`，兼容原版只有测速脚的缓存。新驱动保留两次核验过的 `enable` 与 `timing`（时钟、预分频、占空计数），没有增加 SPMI 读写。电脑端根据这些字段复算配置周期、万分比和候选档位，逐项核验 GPIO9 与 L16B，拒绝不一致、截断或声称已测速的数据。[主机模拟](../tests/nx729j_fan_host.cpp)直接把驱动生成的 40 份记录送入 SSH 解码器，包含 `9def95e` 实机回放、两种定时器全部档位、停用、其他波形源、访问失败和供电状态不一致。

温度用 `--temperature` 独立读取。两条命令都是缓存，可能来自不同时刻，不能据此闭环调速。当前没有实机的连续转速信息。

## 硬件依据

| 离线依据 | 结论 |
| --- | --- |
| [Linux DTS fcd37871](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L70-L81) | PM8550 L16B 供电，GPIO9 输出 LPG3 的 25 kHz PWM。TLMM GPIO174 按下降沿计数，每转 2 脉冲。 |
| RM8Pro HyperOS4 Release 的 `vendor_boot.img` 和 `dtbo.img` | 7 份基础树没有风扇节点。覆盖层索引 14 的片段 0、67–69 指向 GPIO174、GPIO9、3.312 V 和 LPG 0xeb00。未见独立使能脚。`pinctrl-kalama.ko` 的 GPIO174 配置和输入地址为 0x0f1ae000、0x0f1ae004。 |
| 同包 `soc_fan.ko`、`pwm-qti-lpg.ko` | `fan_level_set` 按档位控制供电和 PWM，运行周期 40000 ns，覆盖树中默认的 1000000 ns。SID 1 的 0xeb46 位 7 表示 LPG 输出使能。 |

`soc_fan.ko` 在 500 ms 内计下降沿，`fan_speed_show` 把计数乘 40，等效每转 3 脉冲，并在高档位修正显示值。低速检查还可能重新上电。两套换算有冲突，须先校准每转脉冲数。当前没有接管共享中断、清除锁存位、改引脚或操作电源。单次电平和毫秒级轮询均无法可靠测速。


`sudo sh scripts/nx729j-hardware.sh fan` 通过 `kern.nxprobe=4` 触发一次只读观察。之后用 `sysctl -n kern.nxfan` 查看缓存。若系统休眠、启动参数不匹配或已有温控服务占用，采样会被拒绝。测速要求完整连续计数、已校准的每转脉冲数和转速上限。实机缺少独立边沿计数和校准，保持 `rpm=na`。

### 测速校准限制

[原厂模块校验](../scripts/nx729j_ramdisk.py)复核了 `nb_fan_gpio_proc` 的中断类型 2、`fan_hrtimer_hander` 的 500000000 纳秒窗口、`fan_speed_show` 的乘 40 路径以及每档 8000 纳秒的 PWM 步长。同一个下降沿计数为 C 时，500 毫秒窗口内的原始公式为 40C。超过 4000 后，原厂第 3、4、5 档还会分别取 40C 与 C 加 13000、16000、19000 中的较大者。因此原厂显示数不能作为脉冲校准基准。Linux 的两脉冲算法同一窗口会得到 60C。没有独立测速依据前不选择其中任意一个作为实际转速。

模块核对依据为本地新版 ROM 的 `soc_fan.ko`，SHA-256 为 `13c49fab805867670e80bfc2209c5f902dc1a250680719330e7ec234ea5d806c`。

### 反馈与停机

[测速和调速模型](../package/NxFanFeedback.h)只供主机测试。下降沿计数由独占的计数源提供，读取单次 GPIO 电平无法生成这个计数。每次使用真实时间差，在 500 至 1000 毫秒之间接收完整窗口。中断丢失、外部归属、配置改变、时钟回退、复位或跨休眠的数据均作废。计数源必须能标识上述情况，否则不接入。原始脉冲数可以保留，未校准时不输出 RPM。

校准要求在同一归属下用两段不重叠、转速范围互异的独立光学测速记录。各段允许一个脉冲的相位误差，只有两段都唯一指向每转 2 脉冲或都唯一指向 3 脉冲且已有独立的转速上限时才接受。不能从系统显示数反推。换引脚、丢失归属或唤醒后不继承旧校准。

控制器用本窗口采集的 CPU0 温度和前一档选择下一档。启动前核对停转窗口和专属供电。每笔定时器访问前后均检查归属和供电。运转中计数丢失、停转、超限或温度过期会终止当前会话，只尝试释放本次申请的供电，不自动重试。正常退出先释放供电再恢复 PWM 使能字。未确认释放时保留未完成状态。主机测试覆盖每一处供电归属及就绪检查失效、冷却后停机、惯性转动、两种合法引脚配置与两种脉冲校准。手机端没有注册中断、轮询器或供电后端。

停机滑行到最后不足一圈时，旧模型会错误地永久终止会话。现在仅在断电、计数有效且未超限时继续等待，不发布这段转速，不触碰定时器。仍须经过完整无脉冲窗口才允许重新启动。供电期间不足一圈的记录仍视为故障。关闭时若相同时间戳出现不同边沿计数，按失去归属处理，不再写 PWM。
