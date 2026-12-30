# NX729J 音频硬件适配

## e495789 在线结果

本轮在已登录用户下查询 CoreAudio。设备总数 1，传输类型为 thun，默认输入和输出标识存在，内置设备和内置输入、输出均为 0。系统的 IOAudioEngine 数量也为 0。没有申请麦克风权限、录音、播放或开启功放。

分阶段镜像的音频引脚查询在本次开机不可用。后续[本地代码](../package/NxBeforeClaim.h)允许在第一次接管 IPCC 前单独读取 GPIO108 和 121 至 124。手机用户进程已用模拟映射执行读取逻辑。真实器件、总线和准入仍待检查。L15B 同时涉及音频、无线与 USB，中继资源预览中它的表项尚未通过校验。

## 已接入的保护与观测

`NX729J_AUDIO=1` 下，`AudioProbe.cpp` 在分配或创建线程前拒绝所有 Sheng 音频模式。日常镜像保持 `audio=0 adsp=0`，本轮分阶段镜像为 `audio=0 adsp=2`。小米 Pad 6S Pro 的二级 MI2S 会重配 GPIO121–124，恰好占用本机两颗 TFA 的复位和中断线。其六颗 CS35L43、GPIO90 共用复位以及两路功放 I²C 均不适用。原录音分支也先运行扬声器初始化，仅关闭 ADSP 无法消除风险。

`NxAudio.h` 只在显式请求时读取 TLMM。按正序、逆序各观察一遍，每次先后检查配置。任意一次变化即停止，不再访问已变更的引脚，整组配置和电平均丢弃。电脑端使用 [SSH 读取工具](../scripts/nx729j-live.py) 的 `--hardware audio` 核对 `kern.nxaudio` 缓存的方向、归属和有效位。按下表从左到右输出 `cfg` 和 `level`。

| GPIO | 108 | 121 | 122 | 123 | 124 |
|---|---|---|---|---|---|
| 接线 | WCD9385 RESET | TFA 0x34 RESET | 0x34 IRQ | TFA 0x35 RESET | 0x35 IRQ |
| 读取 | 输出锁存 | 输出锁存 | 输入位 | 输出锁存 | 输入位 |

`stable` 表示两遍读数一致。`config` 表示部分引脚的归属、功能或方向不符，保留完整配置，跳过对应 IO，显示 `na`。`changed` 时全部电平作废。无寄存器写入、I²C 访问、清中断、上电、播放或音量动作。结果不能说明检测到耳机、功放在线或已经出声。

## 参考与后续顺序

1. [同机 Linux DTS](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L252-L331) 使用 WCD9385、GPIO108 低有效复位、L15B 1.8 V 和 BOB1。优先做 3.5 mm 耳机。需先单独验证 ADSP、共享供电和 SoundWire 双端身份，再按 `RX_CODEC_DMA_RX_0`、RX macro、swr1 构造耳机播放路径。录音走 `TX_CODEC_DMA_TX_3`、TX macro、swr2。现有 Sheng 录音只找 TX 首个设备，不能验证 RX 或插孔检测。
2. HyperOS4 Release 的 `images/dtbo.img` 第 14 号条目（从 0 开始）片段 51、53、72 与本地 `compare/zte.dts` 第 21716、28300、28389、28535 行相符。WCD RX 和 TX 的从设备地址分别为 `<0xd 0x01170224>`、`<0xd 0x01170223>`。两颗 TFA 在 `qupv3_hub_i2c4`（0x00990000），与右侧马达共享总线。需核对功放型号、复位极性、固件、机型校准和保护参数后再考虑扬声器。[Linux 项目说明](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/README.md#L31) 确认 ALSA 拓扑和功放应答，未给出本机扬声器安全增益。

主机模拟已通过 `python -B -m unittest discover -s tests -p test_nx729j_audio.py -v`。覆盖模式 0–16、地址、归属和高位、方向、变化、全一读数、忙碌、短缓冲及映射失败。分阶段镜像接管前查询还需内核构建和真机验证。

## WCD9385 双端身份与通道

[设备树检查器](../scripts/nx729j-io-wiring.py) 已读入 7 份基础树，核对第 14 号覆盖配置中的局部引用、接口定义、时钟相关的基址、中断、GPIO 与供电关系。按 [Linux 高通 SoundWire 枚举](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soundwire/qcom.c#L586-L615) 还原六个设备标识字节。低地址字的最低字节先传，再接第二个字的低两个字节。由此确认两个看似不同的地址与同机 Linux 一致。

| 方向 | 控制器 | 厂商地址的两个单元 | 恢复的设备 ID | 固定 UID | 从端口 1 起对应的主端口 |
|---|---|---|---|---|---|
| 耳机播放 | swr1，0x06ad0000，SPI 155 | `0xd 0x01170224` | `240217010d00` | 4 | 1、2、3、4、5 |
| 采集 | swr2，0x06d30000，SPI 496，唤醒 520 | `0xd 0x01170223` | `230217010d00` | 3 | 2、2、3、4 |

固定 UID 与每次枚举时分配的设备号相互独立。[NxWcd.h](../package/NxWcd.h) 要求调用者先持有两侧的供电、复位和 PRM 时钟，且在拔出、复位、丢失时钟时作废当前序号。按 RX、TX、TX、RX 的顺序复查总线状态和全部设备号。遇到中断待处理、同一 ID 重复、端点对调、重新枚举、寄存器读取失败或切换了配置组时停止。读取枚举表不清中断、不读命令 FIFO、不启动时钟。当前手动 `kern.nxprobe=9` 仍只看 GPIO，不访问未上电的 LPASS。

两份映射均支持 HPH-L/R 从端口 1 到主端口 1，以及 ADC1/2 从端口 1 到主端口 2，位掩码均为 1 和 2。厂商把 ADC3/4 合并到主端口 2 的高两位，Linux 通用逻辑会沿用从端口掩码，因此暂不混用。WCD 复位为 GPIO108，正常高、休眠低。L15B 供给收发、IO 和降压输入。BOB1 的 3.7 V 是麦克风偏置电源输入，偏置输出配置依次为 2.5、2.7、2.5、2.5 V。这些值均未写入设备。

主机测试覆盖 11×11 种设备号、每次读取失败、失去所有权、位变化、插拔、占用和声道范围。没有启用 ADSP、播放或录音。I²C4 上的 TFA98xx 0x34、0x35 与右马达 0x5a 共享控制器，具体功放型号和校准文件仍待确认。

## TFA 版本核对

HyperOS4 移植包的启动文件名含 `tfa9873plus`。其中加载的 `tfa98xx_dlkm.ko` 能识别多个型号，`tfa98xx_i2c_probe` 从寄存器 0x03 读 16 位版本字，低 8 位为 0x73 和 0x74 时分别识别为 TFA9873 和 TFA9874。已对照 vendor_dlkm_a 模块，SHA-256 前缀为 `057d05bf865b631e`。

`vendor_a/firmware/tfa98xx.cnt` 的目标为 Nubia 9874，SHA-256 前缀为 `a117eb8e715166bb`。索引顺序为 0x35、0x34，共用 20 个配置索引。两个 PA 标头都写明 `tfa9874` 和目标字节 0x74，条目名为 `9874_dummy.patch`。这只能确定配置目标。固件内的校准流程不能当作这台手机的实测校准值。

用 [设备树工具](../scripts/nx729j-io-wiring.py) 的 `--accessories` 检查配置头、CRC、各级索引、7 个校准消息的内层 CRC 与结束标志。只读验证，不加载补丁、播放、设置增益或启动校准。须在确认 Hub 4 独占、复位与供电后分别核对两枚实物的完整版本。
