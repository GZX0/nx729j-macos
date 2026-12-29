# NX729J 竞技拨键、肩键与线性马达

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

[同机肩键程序](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-triggers#L56-L90)和[分级按压逻辑](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/scripts/nx-vmouse.c#L470-L490)给出了通道 0 的协议。新增独立的只读采样函数，按大端地址和大端数据解码，先后确认芯片 ID 为 0x20001f00，并在读取基线和差值的前后核对 STAT0。位 0 对应接触，位 8 对应深按。读数不一致、长度不足或芯片身份不符时不生成有效状态。GPIO 中断电平不能代替状态寄存器。

[同机 Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L814-L850)将两颗马达驱动标为 AW86927。厂商设备树包含多种马达参数，右侧还与两颗 TFA 功放共用总线。当前只核对完整路由，未执行复位、波形下载、增益或升压操作。下一步需确认 I²C 控制器的时钟、引脚和独占访问，再分别核对芯片身份及机型校准。

## 独立的引脚配置查询

[同机 Linux](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L1080-L1086)使用 GPIO14 释放 AW22127 复位。厂商树片段 70 的 AW22xxx 节点也使用 GPIO14，片段 71 的正常和挂起状态均指向同一引脚。当前方案只观察配置，不采用 Linux 的输出高电平动作。

在包含此改动的内核中，管理员可执行 `sudo sh scripts/nx729j-hardware.sh accessory`。该脚本通过 `kern.nxprobe=11` 单独调用 [nx_accessory_status](../package/NxTsens.h)。普通账户可执行 `sysctl -n kern.nxaccessory` 复查缓存。

每次仅映射表中 GPIO62、63、9、61、8、60、14，按正序、逆序各读一次 32 位 TLMM 配置寄存器。保留所有高位。仅在两次一致时输出 `st=stable`。发现变化即停止并单独报告变化的引脚和前后值。全一、映射错误、休眠或温控占用时不提供结果。原竞技拨键、温度和风扇查询不会触发此入口。

配置稳定本身无法证明 GPIO 归属、复位电平、肩键按压、马达运行、灯光状态或芯片在线。此路径不读电平、IRQ 或 I²C，不执行硬件写入。模拟测试逐项核对七个地址以及全部 14 个读取位置上的故障和中断，已验证出错停止和映射回收。[SSH 读取工具](../scripts/nx729j-live.py) 的 `--hardware accessory` 仅接受完整缓存或已核对的变化记录，不启动采样。

## 验证范围

`python -B -m unittest discover -s tests -p test_nx729j_game_switch.py -v` 覆盖全部 16 位引脚配置组合、单轮及跨轮变化、两侧肩键寄存器顺序与短读、两侧马达同地址消歧。主机 SSH 解析见 [HardwareReports](../tests/test_nx729j_live.py)。新代码仅通过主机模拟。肩键采样尚无真机总线提供者，未接入拨键查询、HID 或震动。原有触控、电源和音量键路径保持不变。
