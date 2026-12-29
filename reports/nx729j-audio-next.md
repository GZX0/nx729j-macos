# NX729J 音频硬件适配

## 已接入的保护与观测

`NX729J_AUDIO=1` 下，`AudioProbe.cpp` 在分配或创建线程前拒绝所有 Sheng 音频模式。保留默认 `audio=0 adsp=0`。小米 Pad 6S Pro 的二级 MI2S 会重配 GPIO121–124，恰好占用本机两颗 TFA 的复位和中断线。其六颗 CS35L43、GPIO90 共用复位以及两路功放 I²C 均不适用。原录音分支也先运行扬声器初始化，仅关闭 ADSP 无法消除风险。

`NxAudio.h` 只在显式请求时读取 TLMM。两遍观察，每次先后检查配置。按下表从左到右输出 `cfg` 和 `level`。

| GPIO | 108 | 121 | 122 | 123 | 124 |
|---|---|---|---|---|---|
| 接线 | WCD9385 RESET | TFA 0x34 RESET | 0x34 IRQ | TFA 0x35 RESET | 0x35 IRQ |
| 读取 | 输出锁存 | 输出锁存 | 输入位 | 输出锁存 | 输入位 |

`stable` 表示两遍读数一致。`config` 表示部分引脚的归属、功能或方向不符，保留完整配置，跳过对应 IO，显示 `na`。`changed` 时全部电平作废。无寄存器写入、I²C 访问、清中断、上电、播放或音量动作。结果不能说明检测到耳机、功放在线或已经出声。

## 参考与后续顺序

1. [同机 Linux DTS](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L252-L331) 使用 WCD9385、GPIO108 低有效复位、L15B 1.8 V 和 BOB1。优先做 3.5 mm 耳机。需先单独验证 ADSP、共享供电和 SoundWire 双端身份，再按 `RX_CODEC_DMA_RX_0`、RX macro、swr1 构造耳机播放路径。录音走 `TX_CODEC_DMA_TX_3`、TX macro、swr2。现有 Sheng 录音只找 TX 首个设备，不能验证 RX 或插孔检测。
2. HyperOS4 Release 的 `images/dtbo.img` 第 14 号条目（从 0 开始）片段 51、53、72 与本地 `compare/zte.dts` 第 21716、28300、28389、28535 行相符。WCD RX 和 TX 的从设备地址分别为 `<0xd 0x01170224>`、`<0xd 0x01170223>`。两颗 TFA 在 `qupv3_hub_i2c4`（0x00990000），与右侧马达共享总线。需核对功放型号、复位极性、固件、机型校准和保护参数后再考虑扬声器。[Linux 项目说明](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/README.md#L31) 确认 ALSA 拓扑和功放应答，未给出本机扬声器安全增益。

主机模拟已通过 `python -B -m unittest discover -s tests -p test_nx729j_audio.py -v`。覆盖模式 0–16、地址、归属和高位、方向、变化、全一读数、忙碌、短缓冲及映射失败。尚未内核编译或真机验证。
