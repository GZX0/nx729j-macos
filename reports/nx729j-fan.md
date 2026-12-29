# NX729J 风扇测速

[NxFanSense.h](../package/NxFanSense.h) 仅读取 GPIO174 的配置、输入电平，再复核配置。两次配置相同且符合设备树的 GPIO 输入、上拉、16 mA 设置时，`level` 才有效。`pwm_en` 只接受调用方已核实的 PM8550 LPG 输出使能缓存，默认 `na`。没有供电、电机运行或转速结论，始终返回 `rpm=na`。已用[主机模拟测试](../tests/nx729j_fan_host.cpp)核对地址和访问顺序，尚无真机结果。

| 离线依据 | 结论 |
| --- | --- |
| [Linux DTS fcd37871](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L70-L81) | PM8550 L16B 供电，GPIO9 输出 LPG3 的 25 kHz PWM。TLMM GPIO174 按下降沿计数，每转 2 脉冲。 |
| RM8Pro HyperOS4 Release 的 `vendor_boot.img` 和 `dtbo.img` | 7 份基础树没有风扇节点。覆盖层索引 14 的片段 0、67–69 指向 GPIO174、GPIO9、3.312 V 和 LPG 0xeb00。未见独立使能脚。`pinctrl-kalama.ko` 的 GPIO174 配置和输入地址为 0x0f1ae000、0x0f1ae004。 |
| 同包 `soc_fan.ko`、`pwm-qti-lpg.ko` | `fan_level_set` 按档位控制供电和 PWM，运行周期 40000 ns，覆盖树中默认的 1000000 ns。SID 1 的 0xeb46 位 7 表示 LPG 输出使能。 |

`soc_fan.ko` 在 500 ms 内计下降沿，`fan_speed_show` 把计数乘 40，等效每转 3 脉冲，并在高档位修正显示值。低速检查还可能重新上电。两套换算有冲突，须先校准每转脉冲数。当前没有接管共享中断、清除锁存位、改引脚或操作电源。单次电平和毫秒级轮询均无法可靠测速。


待合并内核上，`sudo sh scripts/nx729j-hardware.sh fan` 通过 `kern.nxprobe=4` 触发一次只读观察。之后用 `sysctl -n kern.nxfan` 查看缓存。若系统休眠、启动参数不匹配或已有温控服务占用，采样会被拒绝。下一步需要独立的边沿计数和已知转速基准，验证休眠恢复及停转检测后再接调速。

模块核对依据为本地新版 ROM 的 `soc_fan.ko`，SHA-256 为 `13c49fab805867670e80bfc2209c5f902dc1a250680719330e7ec234ea5d806c`。
