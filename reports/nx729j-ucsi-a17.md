# NX729J 的 UCSI 初始化与超时

后续[红魔 8 Pro 实测](nx729j-online-2c4d9ee.md)已确认 `2c4d9ee` 能完成基础通知设置和三次 UCSI 1.1 查询。电脑与带电 Hub 返回了不同的对端类型。下文保留先前的离线分析，便于核对命令完成和连接器变更的不同确认流程。

现有证据支持先验证**命令完成通知的初始化**。HyperOS 4 和 Linux 都在查询端口前设置基础通知。NX729J 的 `afe4a8e` 直接查询端口。两边的消息大小、端口编号、状态长度和命令确认位相符。仅凭已读到 UCSI 1.1 后报告超时，仍无法确定是哪一步没有完成。

本文只记录离线比对与验证方案。没有运行 Android 模块，没有发送新的 UCSI 命令，也没有实测通知方案。文中的地址为文件内偏移。

## 比对基准

| 来源 | 定位方式 |
| --- | --- |
| A17 HyperOS 4 移植包的 `boot.img` | Linux `5.15.144-android13`，内建 `CONFIG_TYPEC_UCSI=y`，`CONFIG_HZ=250`。下文 Image 偏移从内核正文开始计数。此镜像的 `boot.img` 文件偏移等于 Image 偏移加 `0x1000`。仅内核正文的 SHA-256 为 `d9d96aec1a6cec11fbce488d8aa1b7fe2044a2bbe912a0fabec3cd8a699de435`。 |
| 同包 `vendor_boot.img` 中的 `ucsi_glink.ko` | 模块偏移从 ELF 文件头计数。模块 SHA-256 为 `04959d6367072b548bc7cc22373713ba12797da90077206546843ac0054a24e1`。仓库的[模块检查器](../scripts/nx729j_ramdisk.py)固定了此指纹与部分通知字段。 |
| Linux 6.18.66 | 本地源码树的 `drivers/usb/typec/ucsi/`。下文附相同版本的源码行号。 |
| NX729J | [查询状态机](../package/NxUcsi.h)和[调度窗口](../package/NxUcsiBridge.inc)以 `afe4a8e5e5483ee20d1b033d482a0cde3a251563` 为准。 |

## PMIC GLINK 报文

各消息以 12 字节头开始。UCSI 的 owner 为 `32779`，请求的 type 为 `1`。下表的报文偏移均从消息头开始，数字以字节为单位。

| 操作 | 请求和回复 | A17 模块偏移 |
| --- | --- | --- |
| `READ_BUF`，opcode `0x11` | 请求 12，回复 64。回复偏移 12 开始为 48 字节缓冲区，末尾 4 字节为返回码。版本、CCI、MESSAGE_IN 分别位于报文偏移 12、16、28。 | `0x1e60–0x1ea4`，`0x183c–0x187c` |
| `WRITE_BUF`，opcode `0x12` | 请求 64，回复 16。请求的 48 字节缓冲区和尾部 4 字节保留位先清零。8 字节控制字写入缓冲区偏移 8，即报文偏移 20。 | `0x2180–0x2198`，`0x21c8–0x21f8`，`0x2428–0x245c`，`0x1824–0x1838` |
| 通知，opcode `0x13` | 共 24。A17 回调读取偏移 12 的 CCI 和偏移 16 的 CC 方向。上游结构体在偏移 16 命名为 `receiver`，不能按此解释努比亚的方向值。 | `0x18bc–0x18c8`，`0x19b4–0x19d8`，`0x1afc–0x1b60` |

可对照 Linux 的 [owner](https://github.com/gregkh/linux/blob/v6.18.66/include/linux/soc/qcom/pmic_glink.h#L12)、[报文结构](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi_glink.c#L19-L55)、[读写路径](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi_glink.c#L77-L166)及 [UCSI 寄存器和 CCI 位](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi.h#L23-L60)。

## 初始化顺序

| A17 Image 偏移 | 行为 |
| --- | --- |
| `0xef6b44`，`0xef6f40–0xef7070` | 发送 `PPM_RESET`，控制字 `0x01`，轮询 CCI 位 27。 |
| `0xef6b58–0xef6b64` | 发送 `SET_NOTIFICATION_ENABLE`，控制字 `0x80010005`。位 16 允许命令完成通知，位 31 允许错误通知。 |
| `0xef6b78–0xef6bb0`，`0xef6bcc–0xef6bd4` | 先同步确认命令完成，控制字 `0x00020004`，再发 `GET_CAPABILITY`，控制字 `0x06`。 |
| `0xef715c–0xef7168`，`0xef73f4–0xef7410`，`0xef7918–0xef792c` | 端口编号从 1 开始。首个端口的 `GET_CONNECTOR_STATUS` 为 `0x00010012`，调用方取 9 字节状态。 |
| `0xef6c00–0xef6c40` | 注册端口后才扩大通知掩码，控制字变为 `0xdbe70005`。 |

Linux 同样[先复位并启用基础通知，再读能力和注册端口](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi.c#L1994-L2056)。[控制字定义](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi.h#L136-L170)将命令完成与连接器变更分别放在 ACK 的位 17 和 16。单次查询只应确认自己的命令。

## 如何区分写入、完成和确认

- A17 模块 `0x243c–0x245c` 分开等待写入回复和同步命令完成。每次上限为 1250 个时钟节拍，按该内核配置折合 5 秒。通知回调在 `0x1afc–0x1b14` 用 `0xa0000000` 筛选 CCI 的位 31 或位 29，另行处理连接器变更。该回调按 opcode 和长度分发，单凭它无法确认实机通知的 type。
- A17 Image `0xef65bc–0xef65f8` 读取 CCI，检查忙、完成、不支持和错误位。`0xef646c–0xef64d8` 读取消息后发送同步 ACK，返回前没有额外轮询 ACK 完成位。这无法证明位 29 会在下一次读之前清零。
- Linux [收到通知后读取 CCI](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi_glink.c#L238-L250)，[按待完成的命令或 ACK 分别唤醒](https://github.com/gregkh/linux/blob/v6.18.66/drivers/usb/typec/ucsi/ucsi.c#L21-L114)。每次 GLINK 读写的等待上限是 5 秒，另有独立的 10 秒 UCSI 完成等待。
- `afe4a8e` 的 `Query::Timeout` 值为 2，整轮共用 4 秒，时钟倒退也走此错误。已保留版本号说明首次读回复通过了版本检查。后续可能仍在等待写回复、命令完成、ACK 回复或最终 CCI。长度不符通常走 `Rejected`。直接放宽整个窗口还会影响电池刷新调度。

## 下一步验证方案

在明确请求首次查询、链路健康且 CCI 空闲时，试验最小通知掩码 `0x80010005`。这是对 PPM 通知配置的写入。独立检查命令完成和对应 ACK 后再查询端口。该方案省略了 Android 的 PPM 复位，固件能否接受仍待实测。

分别记录阶段、写回复、通知类型及 CCI、最后一次读回的 CCI 和耗时。若通知已出现 ACK 完成但读回未见，先核对两者的时序。只收到写回复、观察到方向或出现旧的完成位都不足以发布端口角色。遇到未决回复、插拔或协议异常时不得重放已投递的写入。

本项验证不包含 PPM 或端口复位、全量通知、数据或供电角色切换、VBUS 控制、PHY 接管及 DP 路由。即使查询成功，仍需分别验证主机控制器、Hub 枚举和视频链路。
