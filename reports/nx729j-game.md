# NX729J 竞技拨键、肩键与线性马达

## e495789 在线结果

当前上档为 GPIO17/85 的 0/1。肩键中断 GPIO62/63 均为 0x1。马达相关 9/61 与 8/60 分别为 0x1/0x203 和 0x1/0x1，灯控复位 GPIO14 为 0。以上均为引脚配置，无法据此确认按压、器件 ID 或驱动能力。本轮没有访问外设寄存器，没有复位或输出波形。

## 竞技拨键

旧版真机已读到上、下、上，对应 GPIO17/85 的 0/1、1/0、0/1。旧版会将扩展引脚的所有高位一律报为 `config`，同一轮两次读数之间拨动也可能拼出错误的接点组合。

[改动](../package/NxGameSwitch.h)保留 50 毫秒的六轮采样。每轮先读 GPIO17、85，再逆序读 GPIO85、17，前、中、后均核对完整引脚配置。任何一项变化均放弃判定。两脚相同只能返回未知。暂不绑定操作，不修改性能策略或抢占中断。

按照 [SM8550 引脚定义](https://github.com/torvalds/linux/blob/v6.18/drivers/pinctrl/qcom/pinctrl-sm8550.c#L34-L48) 和 [TLMM 所有权切换](https://github.com/torvalds/linux/blob/v6.18/drivers/pinctrl/qcom/pinctrl-msm.c#L217-L225)，每个引脚须独立通过检查。位 11、12 都为 0 或都为 1 才可读 GPIO。强上拉位 13 只允许与上拉值 3 同时出现。其余未知位、复用功能及输出模式均不读电平。主机端仍接受旧版的 `config`，不会据此猜测位置。

使用 `sudo sh scripts/nx729j-hardware.sh game` 主动采一次。随后普通账户可通过 SSH 读取 `sysctl -n kern.nxgame`。这个值是最近一次缓存，拨动后须重新采样。没有轮询服务，也没有增加登录项。

## 同机硬件核对

已从 HyperOS4 Release 的 `images/dtbo.img` 第 14 项（从零计）核对节点和 `__fixups__` 总线指向。该项 SHA-256 为 `0ab9934aac18d67a3d2c374b4de0452dc1e76015b111f13a09637751eb4ca331`。片段 61 的 `game_sw` 使用 GPIO17 和 GPIO85，去抖值 30 毫秒。[同机 Linux 拨键程序](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-gamesw.c#L225-L286)采用 50 毫秒。

| 器件 | 片段 | 总线和地址 | GPIO |
|---|---|---|---|
| 左肩键 AW96205，SAR 1 | 76 | SE8，0x880000，0x12 | IRQ 62 |
| 右肩键 AW96205，SAR 0 | 75 | Hub 3，0x98c000，0x13 | IRQ 63 |
| 左马达 | 64 | Hub 5，0x994000，0x5a | IRQ 9，复位 61 |
| 右马达 | 62 | Hub 4，0x990000，0x5a | IRQ 8，复位 60 |
| RGB 灯效控制器 | 70、71 | I²C0，0x6a | 复位 14 |

[同机肩键程序](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-triggers#L56-L90)按大端地址和大端数据解码。已纠正先前依据项目说明采用的 ID。移植包的 `aw9620x.ko`（SHA-256 前缀 `3fa75b4f2f044682`）在 `aw9620x_read_chipid` 从 0xff00 读取 4 字节，分别识别 0x20226203、0x20226205 和 0x20226208。[同机程序的检查条件](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-vmouse#L382-L384)和两份配置指向 AW96205，所以只匹配 **0x20226205**。说明中记载的 0x20001f00 恰好等于该包两份应用固件在偏移 72 的小端首字。实机若返回这个值仍须核对启动状态，不能据此放行。

只读采样前后复查身份、SCANCTRL0 和 STAT0。两个覆盖节点均选择通道 0。扫描掩码低 8 位须等于 1，目标机电源和工作模式须另行确认。按 `aw9620x_irq_handle_func` 提取的阈值 0 和 8，0x000 为松开，0x001 为接触，0x101 为深按，单独出现 0x100 时拒绝。基线和差值按有符号 Q10 解码。读数变化、短读、未配置或型号不符均不生成有效按键。不读会清除中断的 0x4410，不写唤醒、扫描、校准或工作模式。GPIO 中断电平不能代替状态寄存器。

[同机 Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L814-L850)将两颗马达驱动标为 AW86927。厂商设备树包含多种马达参数，右侧还与两颗 TFA 功放共用总线。当前只核对完整路由，未执行复位、波形下载、增益或升压操作。下一步需确认 I²C 控制器的时钟、引脚和独占访问，再分别核对芯片身份及机型校准。

## 独立的引脚配置查询

运行 `python scripts/nx729j-io-wiring.py <ROM目录> --accessories`，只读核对 7 份基础设备树、29 个覆盖项和 vendor_a 的 9 份文件。文件检查包括肩键三组镜像的成对一致性、123 个寄存器条目及地址冲突、两张马达表各四个波形的边界及校验和、双功放配置索引。检查不写设备或导出波形。肩键应用与寄存器表均标 AW96205，两份启动文件标 AW96208。两侧文件头的地址字段均为 0x12，右侧实际地址以设备树的 0x13 为准。不能按文件头分配总线或下发镜像。

| 控制器 | SDA / SCL | 中断 SPI | 厂商时钟 ID | 同一控制器的器件 |
| --- | --- | --- | --- | --- |
| SE8，QUP2 SE0 | 56 / 57 | 373 | 111 | 左肩键，SAR 1 |
| Hub 3 | 22 / 23 | 467 | 76、69 | 右肩键，SAR 0 |
| Hub 4 | 4 / 5 | 468 | 78、69 | 右马达、0x34 与 0x35 功放 |
| Hub 5 | 6 / 7 | 469 | 80、69 | 左马达 |

两颗肩键共用 L9B，厂商范围 2.96–3.008 V。两条马达总线在 DTBO 14 声明 1 MHz，而同机 Linux 定义 400 kHz。SE8 声明 GPI DMA，三个 Hub 声明 RTL 且没有独立的 DMA 项。上述信息都不能证明运行时的时钟、所有权、供电或当前 FIFO 模式。

[同机 Linux](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L1080-L1086)使用 GPIO14 释放 AW22127 复位。厂商树片段 70 的 AW22xxx 节点也使用 GPIO14，片段 71 的正常和挂起状态均指向同一引脚。当前方案只观察配置，不采用 Linux 的输出高电平动作。

在包含此改动的内核中，管理员可执行 `sudo sh scripts/nx729j-hardware.sh accessory`。该脚本通过 `kern.nxprobe=11` 单独调用 [nx_accessory_status](../package/NxTsens.h)。普通账户可执行 `sysctl -n kern.nxaccessory` 复查缓存。

每次仅映射表中 GPIO62、63、9、61、8、60、14，按正序、逆序各读一次 32 位 TLMM 配置寄存器。保留所有高位。仅在两次一致时输出 `st=stable`。发现变化即停止并单独报告变化的引脚和前后值。全一、映射错误、休眠或温控占用时不提供结果。原竞技拨键、温度和风扇查询不会触发此入口。

配置稳定本身无法证明 GPIO 归属、复位电平、肩键按压、马达运行、灯光状态或芯片在线。此路径不读电平、IRQ 或 I²C，不执行硬件写入。模拟测试逐项核对七个地址以及全部 14 个读取位置上的故障和中断，已验证出错停止和映射回收。[SSH 读取工具](../scripts/nx729j-live.py) 的 `--hardware accessory` 仅接受完整缓存或已核对的变化记录，不启动采样。

## 共享总线

在包含 [NxAccessoryPads.h](../package/NxAccessoryPads.h) 的内核上，`sudo sh scripts/nx729j-hardware.sh buses` 单独请求 `kern.nxprobe=13`。`audio=0 adsp=0` 日常配置保留原路径。新的分阶段路径只在 `audio=0 adsp=2 nx-co=1 nx-panel=4` 且首次接管 IPCC 前接受请求，还须通过板型、运行状态与独占检查。SSH 选项 `--hardware buses` 只读取已有的 `kern.nxbuses` 缓存并复算两组掩码。分阶段路径尚未加载到手机内核。

按上表顺序观察 8 个 GPIO 的复用配置和 10 个 GCC 时钟分支。两组寄存器按正序及逆序各读一次，共 40 次，忽略无关投票。映射不足、读到全一、选定位变化、休眠或原温控驱动占用都使本次结果失效并清除旧缓存。不会读串行引擎、申请时钟或切换引脚。

| 缓存字段 | 含义 |
| --- | --- |
| `mux` | 低位到高位依次对应 SE8、Hub 3、4、5。每对引脚同时满足功能 1、2 mA、上拉及 TLMM 归属检查才置位。 |
| `votes`、`off` | 位 0–4 为 QUP2 核心、从 AHB、主 AHB、双倍频核心和 SE0。位 5–9 为 I²C Hub 从 AHB、核心和 SE3、4、5。 |
| `gates` | 按四条总线分别检查 `01f`、`0e0`、`160`、`260`。所有相关投票均可见且均不报 OFF 才置位。 |

七份厂商基础树将 Hub 的两个 AHB 名称指向同一个 GCC 90，Hub 2 上另有 FSA4480 和 RTC6226。QUP2 的公共分支还服务蓝牙。未观察到 OFF 不能证明实际频率、引擎协议、供电稳定或软件持有权，不能据此发送事务或关闭共享时钟。

## 限定寄存器的读事务

[NxAccessoryBus.h](../package/NxAccessoryBus.h) 是主机候选实现，尚无真机总线提供者。只有预先准备好的独占 FIFO 才能发起请求。禁止继承 DMA 或中断处理，要求供电、复位、引脚、互连和共用时钟由同一代持有者持续确认。SE8 还须排除 SPI、I³C 和 GPI 占用，确认两侧共用的 L9B 电压符合范围。四条总线只接受同机 Linux 定义的 400 kHz 设置，不主动改动已有的 1 MHz 控制器。

HyperOS4 的 `i2c-msm-geni.ko`（SHA-256 前缀 `a8a7a30e1d7aa217`）给出了 400 kHz 档的分频 2、高 7、低 10、周期 24。位序为每字节高位在先、FIFO 内首字节位于最低 8 位。每笔只发送一个白名单寄存器索引，保持 STOP 后重复起始，收 1、2 或 4 字节。必须验证完成、接收末字节数、FIFO 清空及总线释放。没有任意读写接口。

| 目标 | 固定次序 |
| --- | --- |
| 左、右肩键 | 一次只读一侧，先后检查 ID、扫描配置、阈值、基线、差值、阈值、扫描配置、ID。 |
| 左、右马达 | 同地址 0x5a 严格区分控制器。寄存器 0x57 返回大端 0x9270 后才读两次 0x3f 原始状态，再核对一次 ID。依据 `dual_haptic.ko`（`796f7c0b294cd864`）的 `parse_chipid` 和 `aw8692x_get_glb_state`。 |
| 双功放 | 按地址 0x34、0x35、0x35、0x34 各读 0x03。保留完整的 16 位版本，仅低字节 0x74 与当前配置目标一致时接受。 |

任一错误都不发布样本。每笔限时 2.5 ms，全组 30 ms。只有 SE8 仍独占、同一命令超时且确认仍忙时才尝试有限取消和中止。若中断异常、所有权变化或无法确认已释放，调用者必须保留异常状态。厂商的 RTL 控制器在特定异常下另需处理 0x210，故 Hub 3 至 5 不套用 SE8 取消流程，也不直接写该寄存器。未在真实硬件上发送事务。

## 验证范围

`python -B -m unittest discover -s tests -p test_nx729j_game_switch.py -v` 覆盖全部 16 位引脚配置组合、单轮及跨轮变化、两侧肩键寄存器顺序与短读、两侧马达同地址消歧。主机 SSH 解析见 [HardwareReports](../tests/test_nx729j_live.py)。引脚路径已通过电脑端与手机用户进程模拟。肩键采样尚无真机总线提供者，未接入拨键查询、HID 或震动。原有触控、电源和音量键路径保持不变。
