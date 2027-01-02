# NX729J 构建与诊断

## 2027-01-02 已安装系统的桌面镜像

[70e0d69 内核与签名客户端](https://github.com/GZX0/nx729j-macos/actions/runs/53290720776) 已在 macOS 26 构建。以 [d0eb069 实测](nx729j-online-d0eb069.md) 为对照，修正了 [74ffd84 黑屏包](black-screen-live-2027-01-02.md) 漏掉的板级固件和启动容器。136 个模块共 735 项测试通过。镜像校验和真机结果分开记录。

| 校验项 | SHA-256 |
| --- | --- |
| 原始内核 | `43dba0eea56ea10622e445ad7411257a72ffeaa21ac75a8d993b57e020453909` |
| 镜像内核 | `cc229989f2dd21a2a22e0f5d12e690ba824d98570393d92b4a8fcd9a9fb80e15` |
| 最终 boot_a 镜像，71,872,512 字节 | `c4f68f19a71315bd17fc41bb4c7765cb24754f17e1e1f051ebe1bedfd98a9e1d` |
| 稳定回退 d0eb069 | `09d60737264aa59a45e561bb90b8fb4acb0f0a04b9f412eb88aaf9f9157bc382` |

### 本地配对与回读

已有 192 GiB Data 的安装使用 `target=kernel`、`os=macos-27`、`screen_settings=true` 和原安装身份。先核对 Actions 的提交、运行号、两份归档摘要、解密出的内核摘要与签名程序摘要。下载的 Mach-O 只作为本地封装输入。下例在本机已验证的 R5 原件所在目录执行，使用同一次构建的两份输入及其摘要。仅第一条命令生成一份新镜像。复核已有文件时只执行第二条。

```sh
python3 "$repo/scripts/nx729j-rotation-image.py" "$r5" "$worker" "$image" \
  --kernel "$stage" --kernel-sha256 "$stage_sha" --worker-sha256 "$worker_sha"
python3 "$repo/scripts/check-nx729j-desktop.py" "$image" "$r5" "$stage" "$worker" \
  --kernel-sha256 "$stage_sha" --worker-sha256 "$worker_sha"
```

两份通过校验的镜像均在 `__DATA_CONST` 的 `0xed6000` 处包含唯一红魔 A740 固件，FAT 空闲簇 39,600，启动项为 macOS 和 Power off。复核工具根据实际内核段和对象长度定位固件，后续版本允许地址变化。旧的外层清单修补包不可作为回退件。保留启动时 `usb=0`，先核对显示，再执行[一线通检查](nx729j-reference-plan-2027-01-02.md)。

## 2026-12-30 e495789 启动前中断检查

[构建 52774944108](https://github.com/GZX0/nx729j-macos/actions/runs/52774944108) 使用 [e495789](https://github.com/GZX0/nx729j-macos/commit/e495789ba3933e2189ba374eb4a0b0339c766f0b) 和 macOS 26，单次构建内核耗时 15 分 12 秒。分阶段版只写入 boot_a 一次，发送和写入均为 OKAY，未回读手机分区。重启时 USB 断开，电脑未收到最终回执。用户确认已进桌面并自动联网，SSH 连接正常。

| 本机目录 `ci-52774944108` | SHA-256 |
| --- | --- |
| 分阶段验证 `nx729j-e495789-adsp-online.img` | `4bf753580b995a477c13e752f76b3aab08be79fc8e92259d4970d4e54d554a08` |
| 关闭 ADSP 的备用版 `nx729j-e495789-control-center.img` | `0a32082a37e09e29c650c348272b805254bf80242ca1926101c0fba74e621d1a` |

两份镜像均为 71,507,968 字节，已从磁盘独立解包，内核内容一致。两项菜单、原安装的 192 GiB Data 配对、信任与系统卷策略、A740、WCN7850、2× 横屏、触控、亮度、按键和 SSH 启动参数均已核对。分阶段版需手动请求 ADSP，不会在开机时自动启动。两版均为 `usb=0`，不主动切换角色，不启用 Hub 或 DP。

校验了 66 个强定义、9 个控制项、35 个接口名以及 TCS1 供电流程。与旧内核对照确认新增 `start → nxFinalIrqs`、中断复查、休眠、共享内存检查和 IPCC 所有权检查的调用。中断拒绝路径可以到达 GIC 屏蔽函数。三项新增状态和两条日志格式均已核对。记录见同目录 `verified-ipcc.json`、`verified-tcs1.json` 和 `SHA256SUMS.txt`。

[实机中断记录](nx729j-pdc-next.md)显示 IPCC 在主 DSP 复位前持续挂起，三次等待后未消退，已完成清理。后续的 AOP 回执处理尚未编入该镜像。只有收到 SMP2P READY 后才可继续验证 GLINK 和 UCSI。[USB-C 验证步骤](nx729j-typec.md)区分供电、数据角色和实际枚举。

## 2026-12-30 7ecc54f USB 通信前置修复

[构建 52726370189](https://github.com/GZX0/nx729j-macos/actions/runs/52726370189) 对应 [7ecc54f](https://github.com/GZX0/nx729j-macos/commit/7ecc54fe12de10a2e61df8cc587fa9af33e96d5e)。只构建了一次 kernel，macOS 26 构建机用时 15 分 25 秒。两份本机镜像均已独立回读。在线版随后写入 boot_a 一次，未回读手机分区。手机已进入桌面并自动联网。SSH 实测已通过供电申请和固件装载，停在主 DSP 复位前的中断检查，详见[实机记录](nx729j-pdc-next.md)。

| 本机目录 `ci-52726370189` | SHA-256 |
| --- | --- |
| 分阶段验证 `nx729j-7ecc54f-adsp-online.img` | `dd1b393077bba9fa65fa4c8a72cd5176039bd7b474c804ab4b738975af1ef9d0` |
| 关闭 ADSP 的备用版 `nx729j-7ecc54f-control-center.img` | `627dfe94c00fcf6f66cd704ab05da21fa9d18e56bbf095a98883f4a1a54309d5` |

两份镜像各 71,512,064 字节，目标分区 boot_a 为 96 MiB。两项菜单、995 字节的启动参数、A740、WCN7850、192 GiB Data 配对、启动信任与系统卷策略均通过检查。保留 2× 横屏、触控、亮度、按键、Wi-Fi 和 SSH。系统运行时仍可正常更新 Data 上的 KeyStore 文件。

基础检查包括 66 个强函数定义、9 个整数控制项、35 个接口名。额外校验确认 `rscIrq` 调用 `armcpu_spi_mask`，`vote` 调用 `armcpu_nx_rsc_rearm`，首次失败记录及其格式串存在。旧内核未包含这三项新增内容。本机保存了 `verified-tcs1.json`、`linked-handlers.json`、`call-sites.json` 与 `SHA256SUMS.txt`。

变更依据见 [TCS1 对照实验](nx729j-pdc-next.md)。分阶段镜像不会自动启动 DSP。下一轮先检查 PDC6 和 ADSP，再根据真实 READY 放行 GLINK 和 UCSI。USB 主机和 DP 均未打开。电脑端 [分阶段查询脚本](../scripts/nx729j-usb-role.sh) 在发起构建后单独完成，使用时通过 SSH 传入。含该工具的 37 项 USB 回归通过，包含 17 项查询测试。模拟无法确认真机枚举。

## 2026-12-30 f66edbc 分阶段版

[构建 52717551011](https://github.com/GZX0/nx729j-macos/actions/runs/52717551011) 对应 [f66edbc](https://github.com/GZX0/nx729j-macos/commit/f66edbc4bb6e9289ff62df2658e2b574f113b647)。macOS 26 运行机用时 13 分 11 秒。只刷入在线版 boot_a。用户确认桌面和自动联网，SSH 通过本地热点和 Tailscale 验证。保留原有系统、Data 及两项菜单。fastboot 发送、写入和重启成功，独立回读针对电脑镜像，未回读手机分区。

| 文件 | SHA-256 |
| --- | --- |
| `nx729j-f66edbc-adsp-online.img` | `28db39252a25cec0435738ea9498c94c3ab2df95b21341932e9d47d05297ca95` |
| `nx729j-f66edbc-control-center.img` | `dc9293446ab85bad81057325ddc7efda78a1613abea80650f0eb03494797d317` |

两份均为 71,507,968 字节。验证了 66 个强函数定义、9 个整数控制项以及 4 个分阶段入口的直接调用。[真机结果](nx729j-pdc-next.md)为 PDC6 使能成功，ADSP 在 TCS1 阶段失败，GLINK 和 UCSI 未执行。[USB 后续检查](nx729j-typec.md)使用带代次核对的单次命令。

## 2026-12-30 SPI486 屏蔽测试版 3b03ab7

[构建 52707442961](https://github.com/GZX0/nx729j-macos/actions/runs/52707442961) 对应 [3b03ab7](https://github.com/GZX0/nx729j-macos/commit/3b03ab78297be8086c8b9dd9688b4b6ed306069b)，包含自 8efec2c 起的 7 个提交。macOS 26 运行机用时 12 分 57 秒。使用 `target=kernel` 和 `screen_settings=true`，仅编译一次。**在线版已写入 boot_a，用户确认进桌面和自动联网。SSH 已完成 [SPI486 屏蔽下的写入及三次采样](nx729j-pdc-next.md)。**

| 本机 ci-52707442961 中的镜像 | 用途 | SHA-256 |
| --- | --- | --- |
| nx729j-3b03ab7-adsp-online.img | 已刷入。可从 SSH 单独测试 SPI486，开机不会启动 ADSP | `fdaa26415dc397424e604a42aa26c96847f845800b50bbc37a27f5589acce5e5` |
| nx729j-3b03ab7-control-center.img | 同内核备用版，关闭 ADSP，未刷入 | `d101dbf9cca62cefcb7b57ab407b683e8138f29b1c56eb852e050d9ed7cb13a4` |

- 两份均为 71,503,872 字节，保留两项菜单和 995 字节启动参数，沿用原有 192 GiB Data。原生横屏 2×、直触、硬件亮度、按键、KeyStore、无线和 SSH 沿用上版配置。
- 源码快照通过 234 项回归及 4244 条 ADSP 核心检查。加密 ZIP 的 SHA-256 为 `598b5210ca845edf9fedbcedf56969e536d460bcd190ae1bd086acca30900253`，解密后内核为 `dc12ad611e0ed6afae717b579de4bbd8891ea3734b60890acc25bbf81a5a82bc`。独立解包确认两份镜像装入 A740 固件后的内核均为 `d8f03ca126dface8c6f4e6a2070d31b6b0c315c28138c272abe38bdbeb88ecc6`。
- 验证 62 个强函数定义、5 个 sysctl 注册和 31 个接口名。核对实际调用 `_nx_spi_action → _nx_pdc_spi → _armcpu_nx_pdc_guard`。检查结果保存在产物目录下的 `linked-handlers.json` 和 `call-sites.json`。
- 核对三份备份的设备编号、kalama、槽位 a、解锁状态、引导程序模式和 96 MiB 分区容量。fastboot 预读 super 不受支持，发送和写入 boot_a 以及重启均为 OKAY。没有回读手机分区，没有写入 super 或重建系统和 Data。上一版实测可回退镜像位于 `ci-52696630792/nx729j-8efec2c-adsp-online.img`，刷前已核对摘要。
- 手机 macOS 27.3 26C5035r。在该次启动中 SPI486 由全 1 变为边沿，PDC6 使能位始终为 0。ADSP 保持关闭，UCSI 离线。实测记录单独写入本机 `ci-52707442961/device-trials.json`，保留打包时的静态记录。

## 2026-12-30 红魔 UCSI 通知与 PDC6 测试版 8efec2c

[构建 52696630792](https://github.com/GZX0/nx729j-macos/actions/runs/52696630792) 使用 [源码 8efec2c](https://github.com/GZX0/nx729j-macos/commit/8efec2cc2d7a0bea5987e15aa5d0bcbdbbe8e13b)，macOS 26 运行机用时 12 分 41 秒。只构建一次内核，启用 `screen_settings`，沿用原有 192 GiB Data 的配对。**在线版已写入 boot_a，用户确认进桌面并自动联网，SSH 可用。**

与三份本机备份核对设备身份后，确认槽位 a、分区 96 MiB 和文件摘要。fastboot 预读 super 返回不支持，未写入 super。发送和写入 boot_a 以及重启均返回 OKAY，未做分区回读。macOS 27.3 报告新增的 `kern.nxpdc_pin`，初值为 0，独立试验后为 2。详见 [真机结果和剩余限制](nx729j-pdc-next.md)。

| 本机 ci-52696630792 中的 boot_a 镜像 | 用途 | SHA-256 |
| --- | --- | --- |
| nx729j-8efec2c-adsp-online.img | 已刷入。ADSP 不自动启动，手动测试 PDC6 后本次开机仍禁止启动 DSP | `383ca0d1aaa63de7814ae7270bbd65108f471ce9178767ba66d899fcff5bd914` |
| nx729j-8efec2c-control-center.img | 同一内核的日常配置，关闭 ADSP | `c56fc56cf3141078826ef1083f8fa3c98410b10ddaa8b68bb558a0f804062ef2` |

- 两份各 71,503,872 字节，低于 96 MiB。两项菜单及 995 字节启动参数分别与 70fd20c 一致。保留原生横屏 2×、触摸、亮度、按键、KeyStore、Wi-Fi 和 SSH。系统和 Data 卷未重建，首次启动时系统仍可能更新钥匙串文件。
- 独立源码检出通过 207 项测试和 4244 条 C 断言。加密 ZIP 的 SHA-256 与 GitHub 一致。解密内核的 SHA-256 与构建日志一致，为 `609ed09a661c74d0da13619b65a0d574cd96d533792e48d9474a415c80981790`。安装原有 A740 固件后，镜像内核均为 `e3203ddbdc17e3f5dd9790662a2ae64eaaa0a4761a267c1433708ce43a994d67`。
- 核对 60 个可执行函数定义，检查了 `kern.nxipcc_claim`、`kern.nxpdc_parent`、`kern.nxpdc_pin`、`kern.nxbat_start` 的注册和处理函数。独立解包验证 30 个接口名、UEFI、DTB、两份 FAT、GPU、无线组件、Data 配对、信任及根卷策略。
- 本版含 [QRTR 与 UCSI 修正](nx729j-typec.md)和 [PDC6 手动测试](nx729j-pdc-next.md)。尚未实测看门狗中断到达、ADSP 启动或 UCSI 回包，USB 主机和 DP 未启用。保留 `ci-52687819266` 中已实测进桌面和联网的上版在线镜像。

## 2026-12-30 中断分步验证版 70fd20c

[构建 52687819266](https://github.com/GZX0/nx729j-macos/actions/runs/52687819266) 已成功。[源码 70fd20c](https://github.com/GZX0/nx729j-macos/commit/70fd20cc8f6b588a84e99ebb3ba9cc913eac8ae4) 包含 100eb67 以后的 7 个提交。macOS 26 构建机运行 14 分 22 秒，沿用 `target=kernel`、`screen_settings=true` 和原安装的 Data 配对。两份镜像位于本机 `ci-52687819266` 目录内。**在线版已写入 boot_a，已进入桌面、自动联网并完成两项 SSH 测试。**

| boot_a 镜像 | 用途 | SHA-256 |
| --- | --- | --- |
| nx729j-70fd20c-adsp-online.img | 当前实机版本。可通过 SSH 验证 IPCC 和 GIC518，ADSP 不自动启动 | `43db9ff645afc3615ffdb03d9036afd0161aa730943ea6f8d84e5b63b9de3797` |
| nx729j-70fd20c-control-center.img | 同内核的日常启动配置，ADSP 关闭 | `38543c0015e056a62cf5dd63651496e51433019e833393c62ed9c65fd5746e02` |

两份均为 71,491,584 字节，低于 96 MiB。各自的两项菜单和 995 字节启动参数与 100eb67 对应版本一致。保留原生横屏 2×、直触、亮度、按键、KeyStore、Wi-Fi 和 SSH。没有重建 Data 或系统卷，也未启用 USB 主机、升压或主动切换角色。系统启动时仍可能正常更新 Data 上的钥匙串文件。

- 在按仓库原始换行格式检出的独立副本上，174 项相关回归测试及 4244 条底层 C 检查通过。加密归档摘要和 GitHub 一致，解密后内核 SHA-256 与构建日志一致，为 `b75b111b890fd178b15c38a64b302e8650c6da73fc58b2d1f6226f25e239acbf`。
- 在 Mach-O 内核中验证了 57 个函数定义，以及 `kern.nxipcc_claim`、`kern.nxpdc_parent`、`kern.nxbat_start` 的注册表和处理函数。镜像独立回读验证 29 个接口名、引导头、UEFI、DTB、两份 FAT、Data 配对、无线组件、GPU、信任和根卷策略。换入 A740 固件后两份嵌入内核 SHA-256 均为 `9f4a41b5129ef72190ecc46fc360684a8606b0dd070a7dc39e141fb3704b037c`。
- 刷写前核对了两份本机备份中的设备编号、槽位、解锁状态、分区容量和镜像摘要。fastboot 自动读取 super 前 1 MiB 时返回 `unknown command`，发送和写入 boot_a 均为 OKAY。确认失败行只涉及读取 super 后单独发出重启，返回 OKAY。没有重复刷写、写入其他分区或从手机回读 boot_a。
- [两项实测](nx729j-pdc-next.md)后，IPCC 已切到显式确认，GIC518 已预留并屏蔽，SPI486 配置字仍全 1。本次开机内 ADSP 启动被测试逻辑禁止，UCSI 仍离线。面板亮度目标和回读均为 2007，前后两次采样的 41 个温度点均有效且无告警。电脑直连期间 USB 受电和 Wi-Fi 正常。实机结果单独保存在本机 `ci-52687819266/device-trials.json`，保留原始构建清单不变。

## 2026-12-30 手动 ADSP 与日常版 100eb67

[构建 52678896575](https://github.com/GZX0/nx729j-macos/actions/runs/52678896575) 已成功。[内核源码 100eb67](https://github.com/GZX0/nx729j-macos/commit/100eb67c8bb7f559a91988d6f966670c9683ebf9) 合并了自 9def95e 起的 21 个提交。macOS 26 运行机耗时 12 分 56 秒，使用 `target=kernel` 和 `screen_settings=true`。在线版随后写入手机的 `boot_a`，已进入桌面并恢复自动联网与 SSH。ADSP 未启动，UCSI 离线。

| boot_a 文件 | 使用场景 | SHA-256 |
| --- | --- | --- |
| nx729j-100eb67-adsp-online.img | 当前实机版本。保留联网与桌面，管理员可手动请求 ADSP | `b12e5207a5b4dfc30876b3e61d1c73e57149a7fb49899361d45ced409ebf2e1c` |
| nx729j-100eb67-control-center.img | 同一内核，日常启动，沿用已验证的菜单，ADSP 关闭 | `d1954ee06af57d9c05c1c458b5dfc34c80236c32c4e02f272f838784edd71107` |
| nx729j-9def95e-control-center.img | 上一版已实测可联网和调光，保留回退 | `06f14f028a77df27c9a7784db265ab3eda31aea32dd171bf7bbba2901286e236` |

两份新镜像各 71,483,392 字节，低于 96 MiB 的 boot_a 容量。均保留 macOS 与 Power off 两项、原生横屏 2×、单指直触、控制中心亮度、按键、KeyStore、唤醒策略、Wi-Fi 和 SSH 自启。在线版的 `adsp=2 nx-co=1 battery=2` 只允许手动请求。该配置会停用部分独立电源观测。两版均未开启 USB 主机或主动换向。未打包新账户或新 Data。

### 本机复核

- 487 项主机测试通过，无跳过。ADSP 底层 C 测试另有 4244 条断言通过。核对内核可执行段的 18 个手动采样入口和 33 个相关函数，以及镜像中的 27 个接口名。
- 对照 GitHub 归档摘要及构建日志，核对解密内核 SHA-256 `63da637af12fb28603290067a47ef2510133ac466638b3e516373125f839e335`。换入手机 A740 固件后，两份镜像中的内核 SHA-256 均为 `0c1d1956c1a9127b3ba141beaba614be9279f4904ad8c6c46d99eb4fb47cfddf`。
- 从磁盘重新解包并验证启动头、UEFI、DTB、FAT 镜像和两份分配表、192 GiB Data 配对、无线载荷、信任缓存及根卷策略。两份菜单参数均为 995 字节，已核对内核内置的看门狗参数。

### 刷写和在线复核

fastboot 自动尝试读取 super 开头时报告 `unknown command`。发送、写入 boot_a 和重启均返回 OKAY。没有写 super、系统卷或 Data。镜像校验针对电脑上的文件，未从手机分区回读。已确认桌面、WCN7850、SSH 和触控、侧键 HID 服务在线。面板目标和回读均为 2007，41 个温度点有效，采样时 CPU 最高 48.3 °C，GPU 40.4 °C，告警位均为 0。风扇测速脚仍显示 `egpio`，在线配置跳过 LPG 读取，`lpg=-9` 不代表风扇故障。

手动启动请求返回非零，仍为 `nxbat_start=1 nxbat_publish=0 phase=0`。复测到缓存第 14 代，三轮 [ADSP 与 PDC6](nx729j-pdc-next.md) 读数一致。系统运行约 35 分钟时 Wi-Fi 和 SSH 仍在线。当前没有电量、USB 主机或外接显示器成功运行的证据。

### 100eb67 之后的本地开发

构建 70fd20c 前，电脑上 149 项相关回归测试通过。在手机通过普通 SSH 账户用 Apple Clang 21 编译并运行 9 组 ARM64 用户态测试，最后一轮启用 UBSan，均通过，临时目录已删除。范围包括 GLINK、sysctl 权限、GIC、看门狗、资源交接、在线启动检查、USB-C、UCSI 与 PMIC 客户端。测试用内存模拟寄存器及远端服务，未加载新驱动。两项新的管理员操作在 `100eb67` 上均不可用。

## 2026-12-30 早期记录，部署 100eb67 之前

SSH 复查结果为 `adsp=0 usb=0 wifi=5`、`phase=0 percent=-1 usb=-1 details=0`、`ucsi=offline gen=0`。手机仍运行 `9def95e`。这轮没有构建内核、刷写、启动 DSP 或切换端口。以下列出下一次合并验证的顺序。

| 检查 | 已完成 | 下一次实机判据 |
| --- | --- | --- |
| 桌面与启动参数 | [两项菜单](../scripts/nx729j-wifi-image.py)可合用 `--native-hidpi --ssh-on-boot --simple-menu --keystore --screen-settings --control-center --battery online`。组合中加入 `--two-finger-scroll` 后参数为 997 字节，省略部分启动诊断和文字显示。 | 保留原生 2×、SSH、亮度和唤醒策略。亮度需要带 `NX729J-DSI-online-v1` 标记的新内核。进入桌面只准备手动请求，`kern.nxbat_start` 应为 1。该配置会停用日常的 SCPQ 等独立观测。 |
| [ADSP 资源与中断](nx729j-pdc-next.md) | 修复 LP0、ACV 域标签误判，已用实机标签回放。未接管共享电源。 | 先核对 `kern.nxbat_plan` 中的八个标签和 `bcm=00000000`。对照同一轮 PDC6 和 IRQ 结果。PDC 3.0.0 要求类型 6、使能 1、SPI486 为边沿。缺读、路由冲突或资源归属不清时停止。 |
| 启动与通道 | 早到的 SMP2P 通知允许一次受限复核。GLINK 发送队列阻塞时保留 RX_DONE。 | 确认真实 READY、GLINK 协商、QRTR 服务和 `charger_pd` 上线。启动请求被接受只表示线程已建立。 |
| [UCSI](nx729j-typec.md) | 复读相同旧回执，修正未发命令超时。首轮电池属性超时可单独检查 UCSI。 | 需要新一代 GET 状态及命令 ACK。`diagnostic=1` 仅证明本次查询有回执。正常模式还要核对 CC、供电方向和数据角色。Hub 需要另外验证 xHCI 和设备枚举。 |

本机使用 A17 固件和内存模拟的硬件、GLINK 与 QRTR 做了 167 项回归，全部通过。覆盖 ADSP、带宽、中断、看门狗、电池、UCSI、端口工具、传感器、亮度、菜单和 SSH 解析。另用原有 C 测试核对 ADSP 底层组件，4184 条检查通过。未链接 macOS 内核，也未触发 GitHub Actions。

## 2026-12-30 带电 Hub 双向实测与端口复核

手机仍在运行 `9def95e`。同一个[带电 Hub 正反插记录](nx729j-typec.md)均显示 USB 供电，手机端插头翻转时 CC2 转为 CC1，GPIO11 从 1 变为 0。两次的输入限流均为 1.5 A。电池充电阶段为停用，PD 协商结果和实际电流未知。UCSI 离线，未枚举 Hub。未接 HDMI 或下游外设。

下一版手动端口查询会在读取 PMIC 前后检查 GPIO11。方向不一致时不提供数据角色或高速通道接线依据。休眠或 DMA 不再就绪时停止发出新的读取。DP 开关仍仅在主机模型内操作。

本轮 30 项定向主机测试全部通过，涉及 Type-C、SCPQ、端口入口、板级引脚、UCSI、DWC3、SSH 脚本和温度接口。端口入口测试覆盖 46 种情形，调用从 `WifiProbe.cpp` 提取的函数，使用模拟硬件。未构建或部署新内核。

## 2026-12-30 补测电池、端口事件与看门狗，尚未部署

在主机复现了只发 PAN 断开通知、只在 UCSI 查询中确认断开以及跨休眠仍接受旧样本的问题。修复后，[插拔时序](nx729j-ac-sync.md)覆盖 12 种事件、每种 8 个时点。另检查了 [PDC 3.0 修订号](nx729j-pdc-next.md)未核对第二处 SPI 配置的情况。电池、供电、ADSP、UCSI、端口和 SSH 解析等 118 项定向回归全部通过，未链接新内核。

SSH 实测仍为 `9def95e`。开机 5364 秒时存储累计写入 189037 次，读写错误、触控坏帧和显示传输错误均为 0，侧键读取失败仍为 1 次。屏幕处于熄屏状态，Wi-Fi 在线。随后重新读取 SCPQ，仍为 USB 供电、充电停用。未发布电量。

## 2026-12-30 插拔期间的电池读数与风扇控制，尚未部署

真机仍运行 `9def95e`。SSH 复核时已运行 3090 秒，累计 140433 次 Data 写入，存储读写错误、触控坏帧、显示传输错误均为 0。侧键采样 265424 次，读取失败仍为 1 次。随后新取的 PM8550B 记录为 `path=usb phase=disabled`。电池服务仍为 0，电量未知。第四次读取的 41 个 TSENS 测点均有效，CPU 最高 48.3 °C、GPU 38.8 °C、DDR 37.2 °C，三组告警掩码均为 0。

| 功能 | 本机完成的工作 | 真机限制 |
| --- | --- | --- |
| [电池与 USB](nx729j-ac-sync.md) | 复现并修复插拔通知使六个属性跨越两次连接的问题。供电通知仅使用两轮一致的有效数据。 | 日常配置未启用 ADSP。普通供电识别无法验证电量。 |
| [三路电压](nx729j-voltage.md) | 核对 A17 模块原始换算，主机逐一覆盖 196608 组通道和原始码。 | 尚未触发硬件转换，未确认整包分压。 |
| [风扇](nx729j-fan.md) | 在主机模型修正 PWM 输出使能、控制字复原和停机滑行误判。 | 两个负载的 L16B 电压要求不同，GPIO174 仍归 EGPIO。未接通供电。 |
| [ADSP 看门狗](nx729j-pdc-next.md) | 主机模型在读取 SPI 后复查权限和中断状态。 | 共享中断配置仍缺少独占交接，不允许跳过。 |

两批定向主机回归分别通过 133 项与 63 项，包含重复用例。第二批加入最后一条温度回复和插拔通知在同一轮接收的情况。没有提交云端构建、重启手机或改变供电设置。

## 2026-12-30 供电与中断适配，待合并构建

手机继续使用 `9def95e`。本轮没有触发 Actions、启动 DSP、修改充电参数或刷机。SSH 复查时系统已运行 2644 秒。Data 写入 130404 次，存储读写、显示传输与触控坏帧计数均为 0。侧键采样 228211 次，累计读取失败仍为 1 次。亮度 1024，驱动仍可用。WCN 为 `st=17 mhi=21 err=0`。

- [外部供电通知](nx729j-ac-sync.md)已接入源码。直连时再次实测 USB 供电、充电控制器停用。暂无电池百分比。下一版可以在 SSH 前台对照 PMIC 和系统结果。
- [电池电流监测](nx729j-bcl-next.md)将回报稳定的外设型号差异。[ADSP 中断和电源请求](nx729j-pdc-next.md)补上 TCS1 状态复核和 PDC6 读取失败的位置。现有等待标记与 Wi-Fi 及触控的请求相符，不能据此断言 DSP 故障。
- 第三次 TSENS 读取 41 个测点有效，无片上告警。CPU 最高 44.8 °C，GPU 36.4 °C，DDR 34.8 °C。[PMIC 告警](nx729j-pmic-alarm-next.md)将保留失败时的总线响应，未清除告警。风扇共享电源仍有冲突，未启动。
- [蓝牙](nx729j-bt-next.md)新增时钟配置和自动门控判别，尚不能配对。USB 主机、外显、音频和 SSC 未上线。

主机回归分批完成。第一轮发现并通过 473 项。追加供电接口联测与 A17 活动槽分配校验后，发现 475 项。最后定向复测 94 项均通过，包含这两个新增用例。模拟检查无法证明新内核已链接或硬件已可用。

## 2026-12-30 合并版 9def95e 单指版真机验证

使用下节的 `nx729j-9def95e-control-center.img`，只写 `boot_a`。fastboot 核对了本机备份中的设备序列号、A 槽、启动分区与存储容量。工具自动读取 super 开头的请求被引导程序拒绝。随后发送、写入和重启均返回 OKAY，未写 super 或 Data。镜像校验在电脑完成，未回读手机分区。双指兼容版未刷入。

机主确认已进桌面、自动联网，控制中心连续调暗和调亮可用，电源键短按熄屏后再按可直接回桌面，亮度保持、触控正常。通过已核验主机指纹的 SSH 读到新内核的 `kern.nxcache`。下列观察来自一次开机，采样时间各自独立。

| 项目 | 结果与限制 |
| --- | --- |
| 亮度 | 首次观察到 3 次写入，读回 1747。反复拖动后达到 147 次，读回 1084。随后达到 168 次，目标与回读均为 1024，`stopped=0 rc=0 retries=161 edges=0`。一次采样返回 panel busy，松手后复查就绪。未重现上次停用，也未覆盖帧交界复核。 |
| 输入与电源 | 开机 703 秒时 63,615 次有效侧键采样中有一次 SPMI 读取失败，最后错误码 2。轮询仍在继续，按下和松开各 4 次，熄屏请求 2 次。电源助手运行，自动熄屏仍为 10 分钟。触控坏帧和显示传输错误均为 0。 |
| 无线与存储 | WCN 为 `st=17 mhi=21 err=0`。93,548 次 Data 写入，读写错误均为 0。 |
| 温度 | 两次 TSENS 均有 41/41 有效测点。CPU 分组最高温 62.2 → 44.0 °C，GPU 45.1 → 37.2 °C，DDR 44.0 → 35.6 °C。未见 TSENS 告警。PMIC 页 10a 和 70a 均为 0 级，70c 状态 −4，未取得结果。 |
| 电池与供电 | 直连电脑时 CC2 受电，VBUS 存在，识别为 CDP，OTG 升压关闭，四项输入限流均为 3000 mA。充电状态 disabled，零电流标志有效。BCL 在 747 页 04 寄存器返回 −5，类型不符，未读电压电流。ADC 状态可读，未触发转换。未发布电量。 |
| 风扇 | GPIO174 为 EGPIO，LPG3 的 PWM 未启用，GPIO9 路由未匹配，L16B 请求 2800 mV 且未就绪。未接管共享电源，转速未知。 |
| 外设 | 蓝牙核对 46 份文件，`check=0 errno=0`，未开射频，未发布传输设备。音频引脚、竞技拨键上档、外设引脚配置可读。未验证蓝牙配对、扬声器、肩键、马达或灯效。DP 开关信息不全，UCSI 离线，未发布 USB 主机。 |
| 传感器与中断 | SMEM 平台为 SM8550 2.0，MTP 匹配。PDC6 两次请求都没有缓存，复测得到 I/O 错误。现有接口不能定位具体映射或读回步骤。DRV2 为 −9，保留 ADSP 关闭，SSC 服务离线。 |

已修正电脑端 [SSH 缓存汇总](../scripts/nx729j-live.py) 对 macOS 空值的处理。未采样时 `sysctl -n` 可能返回成功且标准输出为空。仅在对应采样时间也缺失时按无记录处理。仍拒绝前后版本变化、时间与内容不一致或无效格式。73 项工具测试通过。真机汇总解析 20/21 项，只有 PDC6 缺少结果，离线和报错也计入可解析状态。此修正无需编译手机内核。

下一步优先细分 PDC6 错误阶段，并对照 A17 的 PM8550B 实际外设类型和 70c 页访问限制。保持现有保护检查，不从 USB 限流、PMIC 告警或电池限流器推算电量。

## 2026-12-30 合并内核 9def95e，刷机前镜像回读记录

[构建 52640420820](https://github.com/GZX0/nx729j-macos/actions/runs/52640420820) 在 macOS 26 上成功，运行机用时 12 分 42 秒。设备分支 `fix/nx729j-wcn7850-dma` 的提交为 [9def95e](https://github.com/GZX0/nx729j-macos/commit/9def95eae369b6f4d4c54473a69485c9a03888d8)，包含上次上机以来的 80 个提交。目标为 `kernel`，使用 `screen_settings=true`，保留原安装的 192 GiB Data。没有创建新账户、重建卷、刷写手机或重启。

| 启动镜像 | 用途 | SHA-256 |
| --- | --- | --- |
| nx729j-9def95e-control-center.img | 优先验证，单指直触，控制中心调光 | `06f14f028a77df27c9a7784db265ab3eda31aea32dd171bf7bbba2901286e236` |
| nx729j-9def95e-control-scroll.img | 同内核，双指竖滑兼容，可能误拖 | `bf4abf0f1ebba7d9374c4fbca8b9420ef13230abbe7faf4001240b16bee297de` |
| nx729j-bd4cf97-control-center.img | 上次真机版，保留回退，调光存在已知停用问题 | `473e181258cc4e5cb193bd502d128262b6b63bd97da455221a0fc4b081534ff8` |

两份新镜像均为 71,471,104 字节，适用于这台手机的 96 MiB `boot_a`。本机用未经修改的 R5 启动包和下载的内核打包。以下命令在设备仓库目录执行，文件名代表配套的私有输入，已有输出会被拒绝。

```sh
KERNEL_SHA256=b976f7b116d537a2a08a2b8ddbcdf2354b2f9bdc2ff03acf6b2ce00001f04aa8
python scripts/nx729j-wifi-image.py wifi-wcn7850.img nx729j.macho nx729j-9def95e-control-center.img \
  --kernel-sha256 "$KERNEL_SHA256" --native-hidpi --ssh-on-boot --simple-menu --keystore --screen-settings --control-center
python scripts/check-nx729j-boot.py nx729j-9def95e-control-center.img
```

双指兼容版单独改输出文件名并加 `--two-finger-scroll`。两份菜单与 `bd4cf97` 对应版本分别相同，只有 macOS 和 Power off 两项。保留 2480×1116 横屏 2×、触控、实体键、Wi-Fi、SSH 启动和锁屏策略。日常配置保持 `adsp=0 usb=0 audio=0 cam=0`，未启动蓝牙射频、风扇控制或外接显示。

### 构建验收与下一轮真机检查

- 在干净源码检出指定的 Ath12kWifi 子模块后，466 项主机回归全部通过，耗时 392.965 秒。未跳过无线收包对齐和关联时序检查。
- 已核对 Actions 归档与解密内核的 SHA-256。本地换入手机 A740 固件后，内嵌内核 SHA-256 为 `73506a171bea5ee99daf13d77f507d4d408bae261ea6a7c62328d189edb7c401`。两份磁盘镜像均已重新解包，核对了启动头、UEFI、DTB、两份 FAT、内核、菜单、Data 配对、无线载荷、信任缓存和根卷策略。未读取手机分区。
- 在内核的 `__TEXT_EXEC,__text` 中确认了全部 18 个手动采样函数和另外 22 个相关函数。上一版有 8 个采样函数。新增检查涉及音频引脚、蓝牙、肩键等外设、DP 切换、总线、ADC、平台识别、BCL、USB 输入和电源芯片告警。硬件结果一律待上机核对。
- 首次启动先验证桌面、触控、Wi-Fi、SSH、短按熄屏和唤醒，再小幅调节控制中心亮度，检查 `NXPanelDeferrals`、`admit_lanes`、`edges`、`writes` 和错误。按需读取[手动采样缓存](nx729j-sensors.md#一次-ssh-会话读取缓存)。不得用缓存推断未采集的状态。风扇转速、蓝牙配对、扬声器、Hub 枚举、DP 与 HDMI 输出、SSC 实际读数及电池电量仍未通过真机验收。

## 2026-12-29 切换接入点后的复核与待测改动

真机仍为 `bd4cf97`。新接入点在 2412 MHz，读数约 −62 dBm。下表是通过虚拟网络到手机的往返时间，五组共 180 个请求全部收到回复。后四组未建立虚拟网络直连通道，延迟包含中转，不能直接归因于无线芯片。

| UTC | 收到 / 发出 | 中位数 | P95 |
| --- | --- | --- | --- |
| 19:40–19:57 | 60 / 60 | 13 ms | 30 ms |
| 20:18 | 30 / 30 | 38 ms | 206 ms |
| 21:11 | 30 / 30 | 41 ms | 57 ms |
| 21:42 | 30 / 30 | 40 ms | 264 ms |
| 22:16 | 30 / 30 | 37 ms | 109 ms |

SSH 主机指纹一致，最后一组 `kern.wcn` 为 `st=17 mhi=21 err=0 scans=41 frames=431151`，en0 输入错误 0，输出错误累计 64 未变。日志能确认切换期间有一次关联失败，不能据此确定较早掉线的原因。没有改动网络设置。

22:59 UTC 复查时 SSH 仍可登录，网卡错误计数未增加。23:04 UTC 用[单次 SSH 只读汇总](nx729j-sensors.md#一次-ssh-会话读取缓存)解析 21 项中的 7 项缓存。旧内核没有采样年龄，不能把温度或充电状态当成连续监测。观察到的风扇引脚仍归 EGPIO，PDC6 为 `type_bits=4 enable_bit=0`，尚无第二配置窗的真机读数。

源码新加 A17 电源单项 GET、BCL 限流、三个 PMIC 告警区、SMEM 平台检测及 SSC 发现与试采，见[传感器说明](nx729j-sensors.md)。PDC6 配置要求同时核对第二个 SPI 配置窗。两种只读检查在读取每路 GIC、PDC6、SPI 类型和 DRV2 状态前后复核系统唤醒、触摸供电和启动状态。模拟的 38 次 DRV2 与中断访问、14 次 PDC 和中断访问中逐次注入休眠和供电丢失，确认不继续读取，不发布不完整结果。在线电池模式同时核对启动参数的字面值，长数字截断或附带单位时不能取得共享资源。以上只通过主机回归，先前实测的 PDC6 配置和使能位仍不足以启动 DSP。

### 2026-12-29 合并前主机回归

本地源码 `dcafba0` 运行 `python -B -m unittest discover -s tests -p "test_nx729j_*.py" -v`，466 项通过，无跳过，耗时 399.729 秒。当前工作区提供了原厂 ROM、QcaBluetooth、ShengUfs、DWC3、ACM 和主机 Zig 依赖。另用 `nx729j-io-wiring.py` 复核同包的 7 份基础树、29 项覆盖表、14 个驱动模块、9 个传感器相关 ELF 和 165 项 PHY 配置。测试仅运行在电脑上，未构建或替换手机内核。

本轮可直接使用的改进是 [SSH 缓存汇总](../scripts/nx729j-live.py) 的 `--hardware snapshot`。后续合并版仍保留两项菜单和 2× 横屏，先复查登录、网络、短按唤醒和连续调光。确认电源与中断资源后再考虑 ADSP。主机模拟的 [Hub 和外屏](nx729j-typec.md)、[风扇](nx729j-fan.md)、[蓝牙](nx729j-bt-next.md)、[音频](nx729j-audio-next.md)、[肩键与马达](nx729j-game.md)仍需逐项上机验收。

## 2026-12-29 重新联网后的真机核对

仍是 `bd4cf97`。由机主确认，13:35 UTC 采样时手机通过 USB 直连电脑，未经过 Hub。这组记录不用于推断接入带电扩展坞的行为。通过 SSH 复核主机指纹和运行状态，未更新内核、重启或改 Wi-Fi。已有的只读探针由人工触发，缓存值只代表采样时刻。

| 项目 | 本次读数 | 能确认的范围 |
| --- | --- | --- |
| 无线与显示 | `dma=2 st=17 ep=110717cb mhi=21 err=0`，接收计数 412889 → 413777，熄屏时 SSH 可以连接 | 无线在线，显示闲置时间仍为 10 分钟。未测吞吐和长时重连。 |
| 温度与风扇 | CPU 分组最高 52.3°C、GPU 42.8°C、DDR 41.2°C，未见告警。GPIO174 两次配置均为 `0801` | 测速脚由外部 EGPIO 控制。不能据此判断是否在转。CPU 分组最大值不能替代 Linux 的 CPU0 单传感器温度。 |
| Type-C 与充电 | `cc2 sink rp-3 sm=19 misc=ab`，`chgr=87 en=00 ibat=05 dcdc=e2 usb=11` | VBUS 存在，系统使用 USB 输入。SCPQ 阶段为禁用，零充电电流标志为 1，强制置零标志为 0。Rp 宣告不等于实测电流。无法据此认定直供模式、数据角色或链路速率。 |
| 蓝牙 | `staged=1 marker_match=1 daemon_match=1 running=1 cu_blth=0` | 安装包中的运行标记和守护进程与 /usr/sbin 的文件一致。存在 bluetoothd 进程，未发布高通串口。通用 HCI 节点本身不代表控制器在线。 |
| USB 与音频 | IOUSB 树只见根节点，未见 XHCI、USB 设备或音频设备 | 未实测 Hub、外屏或播放。 |
| ADSP | `rsc=60 ipcc=60 wdog=60 drv2=-9 wait=1/0/7`，PDC6 v3.0 类型 4、使能 0，资源计划 `applied=0` | 计划的 8 个 BCM 请求与主机侧分组一致。未启动 ADSP，未改共享的使能寄存器和电源请求。 |

在原有带指纹的 SSH 命令后用 `--hardware bt-runtime` 可比对两个安装文件、进程和字符设备是否存在。不会打开串口或读取会触发上电的 `kern.qbt_power_on`。用 `--hardware charge-flags` 可按 PM8550B 的 CHG_EN_STATUS 和 IBAT_STATUS 展开五个独立标志，沿用既有 `kern.nxcharge` 缓存，不写 PMIC。电池百分比、实际电流和外接电源类型仍需独立证据。

## 2026-12-29 控制中心亮度与电源菜单

[构建 52481982891](https://github.com/GZX0/nx729j-macos/actions/runs/52481982891) 使用 `bd4cf97`。校验本地镜像后，通过 fastboot 仅写入 A 槽的 `boot_a`。发送、写入和重启成功，未对手机分区做字节回读。两项菜单、Data、原生 2×、自动联网及 SSH 均保留。

| 镜像 | SHA-256 | 使用情况 |
| --- | --- | --- |
| nx729j-bd4cf97-control-center.img | `473e181258cc4e5cb193bd502d128262b6b63bd97da455221a0fc4b081534ff8` | 当前真机，直接触控，保留单指滚动 |
| nx729j-bd4cf97-control-scroll.img | `2c5febed239279e087686e323e5b7fca616995d13b31dd8cf10a3c4e932a1cde` | 双指兼容版，仅本地校验 |

| 项目 | 本机观察 | 仍需验证 |
| --- | --- | --- |
| 内屏 | 控制中心滑块出现，拖动后面板亮度改变。25 次写入有回读，初值 2048，最后确认 1735。下一次写前读 0x52 遇忙，`phase=admit fired=0 rc=16`，工作循环停止调光。 | 旧版没有记录当时的通道状态。事后读到的空闲值无法证明原因。保持暂停，不用桌面工具强写。 |
| 按键 | 更新登录助手后，按住电源约 1.5 秒松开，电源菜单可取消。短按熄屏，5 秒后短按回桌面。按下与松开各 3 次，熄屏请求 1 次，闲置 10 分钟自动熄屏。 | 未从电源菜单执行关机或重启。 |
| 设备状态 | SSH 复测显示 `dma=2 st=17 ep=110717cb mhi=21 err=0`。存储读写、触摸、侧键和显示传输错误均为 0。 | 以上计数不涵盖 DSI 亮度命令。 |
| 供电与温度 | USB 受电，`chgr=87 en=00 dcdc=e2 usb=11 phase=disabled`。一次 TSENS 采样为 CPU 49.5、GPU 40.8、DDR 38.4 ℃，未见告警。 | 电池服务未发布，电量未知。GPIO174 目前由 EGPIO 控制，未取转速。 |
| 蓝牙、音频和 USB | 蓝牙 HCI 类存在，传输层、音频引擎和 USB 主机设备计数均为 0。 | 尚未验证配对、播放、录音、Hub 或外接显示。 |

### 后续源码，尚未编译和部署

- 滑块仅对写前确认的帧交错和争用延后处理，每次间隔 50 毫秒，每个目标最多重试三次。取消、替换和跨熄屏的请求独立处理。增加 `NXPanelDeferrals` 和 `admit_lanes` 以定位失败。
- 写入亮度后，尚未提交的 0x37 或 0x52 若遇到帧交界，只允许当场再确认一次空闲。配置、时钟、显示周期和应答状态须一致。若仍忙则停用，不重播 0x51，也不使用未核实的读数。手动调光入口仍保留严格检查。`kern.nxpanel` 中 `edges` 统计通过复核的读回次数，`retries` 仍只统计读回旧值后等待 20 毫秒的独立复读。
- [主机滑块联测](../tests/nx729j_slider.cpp)把系统请求处理、定时器和 DSI 事务接到同一个内存面板。以合成步长达到第 25 次写入和 1735，注入写前帧交错并换目标，随后反复扫过亮度范围。664 次有效调光中，639 次在读回前重新确认空闲，每步只写亮度一次。第 665 次故意让最后复核失败，保留第 664 次确认值。这是回归场景，真机故障当时没有通道快照，原因仍待核实。
- [板级启动检查](nx729j-menu-guard.md)和运行时隔离覆盖平板键盘盖、指纹、摄像头、隐私灯、背光、双管线扫描、外显、电源及侧键中断。保留手机的图形、触摸、按键轮询与已验证的无线链路。侧键等待迟到的 SPMI 应答完成后读取新样本，避免旧读数触发按键。
- [USB-C](nx729j-typec.md) 检查 Rd、Rp 和 UCSI 冲突。SCPQ 拔线判定排除 GT_VT 单独置位。手动采样后四秒内，`kern.unixnu_pm_settings` 用本机供电路径显示 ac，超时为 na。该项未接入系统电量图标。电源模式设回自动时重新响应 macOS 节能事件。ADSP 带宽交接仍限于主机模拟。
- [蓝牙](nx729j-bt-next.md)、[音频](nx729j-audio-next.md)、[风扇](nx729j-fan.md)和[竞技拨键、肩键、双马达与灯效](nx729j-game.md)已补板级描述和只读检查。没有开启射频、功放、风扇、震动或灯效。

### 一次 SSH 复测

在已有可信 SSH 配置的终端运行 `ssh <设备别名> /bin/sh < scripts/nx729j-verify.sh`（支持标准输入重定向的 shell）。[复测脚本](../scripts/nx729j-verify.sh)也可在手机直接用 sh 运行。无需管理员权限，不触发硬件采样或常驻进程。`nodes` 仅统计系统已发布的设备，`cached` 是上次手动观察，未采样或旧内核缺少的接口会跳过。电池字段为 −1 表示未知。

下次刷入对应新内核后，可分别运行 `sudo sh scripts/nx729j-hardware.sh audio`、`bt`、`fan`、`accessory` 或 `dpsw`，每次只请求一项。当前真机不支持 9 至 12 号请求，旧的风扇请求仅支持测速引脚。

## 2026-12-29 普通熄屏、手动锁定与内屏调光

[8f158d3 的合并内核](https://github.com/GZX0/nx729j-macos/actions/runs/52473597750)已用原始 R5 载荷组装并写入 `boot_a`。镜像 SHA-256 为 `4e5f2c16326ff0088916cc71d4cac558a2be99a1f093409e26e019e22112775c`。原账户自动进入桌面，Wi-Fi 与 SSH 自动恢复。

| 功能 | 真机结果 | 范围 |
| --- | --- | --- |
| 熄屏 | 重启后仍为「永不」，闲置熄屏为 10 分钟。短按熄屏后再短按直接回桌面。 | 苹果菜单手动锁定仍需密码。尚未验证从设置页来回改写。 |
| 内屏亮度 | 双读 2048。先降到 2047 再恢复，桌面工具随后连续降四档到 1920，最终恢复 2048。7 次写入均在 20 毫秒后复读确认，61 个数据包，停止标志为 0。 | 旧工具将第 5 次调暗被拒绝显示为通用错误。已区分测试范围和硬件错误。 |
| 电源 | 拔线后两次均为电池供电，接回为 CC2 受电和 USB 供电。充电控制为 disabled。 | 未测得电量或电池电流。外部显示和 USB 主机未启用。 |
| 电池资源 | LP0、ACV 的时钟域为 10、12，三种带宽预览均通过。DRV2 的等待掩码为 1/0/7，和无线、触摸保留值相符。 | 预览未写入资源。PDC6 未启用，不启动 ADSP。 |
| 输入 | 系统设置长列表单指滑动可滚动，双指竖滑无效。 | 新兼容模式需独立验收。 |

### 下一次合并测试

保留 `--simple-menu --native-hidpi --ssh-on-boot --keystore --screen-settings`。下面两个开关均在本地组装时选择，同一个新内核可分别测试和关闭。仅为参数腾空间时才删除启动计数或 Wi-Fi 日志开关。保留看门狗、触摸、Wi-Fi、SSH 和两项菜单。

- `--control-center` 选择 `nx-bl=1`。内置显示稳定后，从 DSI 双读初始值 2048，符合条件才发布系统亮度服务。该路径不启动平板 KTZ8866 的 I²C 引擎。接收系统的亮度和亮度单位请求，合并连续请求，按上一次读回的值分步调整。每步最多 128，写后校验，丢弃跨熄屏的请求。最低 1024 取自[同机 Linux RM692H0 面板默认值](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/patches/0005-drm-panel-rm692e5-add-nx729j-rm692h0-support.patch#L417-L418)，上限为开机值 2048。系统亮度标尺尚未做实测光度校准。用 `ioreg -l -w0 | grep NXPanel` 核对发布、回读值和错误。出现异常先停止。当前仅主机模拟通过，仍需验证控制中心是否显示滑块、实际写入、拖动和唤醒表现。
- `--two-finger-scroll` 选择 `nx-scroll=1`。两指同向竖移后，沿第一根手指的路径模拟原生单指拖动，锁住横轴。滑块和图标区域有误拖风险。缺省保留原生触控。先在可滚动列表验证，另测抬手、变向、捏合及熄屏后的首次点按。
- 长按电源 1.2 至 2.5 秒松开只发布事件。新版 [登录助手](../scripts/nx729j-login-key.sh) 使用 `install-menu` 才会显示可取消的电源选项，要求未锁定、单一已登录控制台会话。先验证取消、超时和短按。选择操作后还需确认，系统对话框可能倒计时。旧助手仅支持短按。
- 风扇报告保留完整 GPIO174 配置，扩展 GPIO 归属、上下拉或驱动强度不符时不取电平。每转两脉冲的换算仅用于已校准的完整计数窗口，尚未接入真机计数。

旧内核的桌面「硬件亮度」仅用于面板试验。生成方法为 `python3 scripts/nx729j-brightness.py | osacompile -l AppleScript -o "$HOME/Desktop/硬件亮度.app" -`。每次手动调节 32，最多偏离初始值 128，使用系统管理员授权，无常驻进程。移入废纸篓即可移除。启用控制中心测试时，手动写入接口拒绝操作，避免两个调光端同时发命令。

## 2026-12-29 供电、按键和熄屏对照

[构建 52465822460](https://github.com/GZX0/nx729j-macos/actions/runs/52465822460) 的 `a3d35f4` 已写入 `boot_a`。保留两项菜单、原有 Data、2× 缩放、自动联网和 SSH。上机后无线 `dma=2 st=17 mhi=21 err=0`，触摸和显示错误均为零。未启动 ADSP、USB 主机或 DP。

| 试验 | 真机观察 | 仍需确认 |
| --- | --- | --- |
| 电脑直连 → 空口 → 直连 | 首尾两次均为 CC1 受电，VBUS 在，SCPQ 的 CHGR、DCDC、USBIN 为 `87/e2/11`，读到 USB 供电和充电阶段停用。空口两次均为 `07/01/04`，本版报来源未知。 | USBIN 的位 2 表示欠压。新解码在无有效输入、DCDC 已转电池且 USBIN 仅有欠压指示时识别电池。不能推算电量、电流或是否直供。 |
| 空口 Type-C | `st=-7` 对应 SM 在 `c2/c3` 之间变化，前后 MISC 均为 `80`，高三位一致。 | 未确认稳定连接状态。保留严格角色判断，不向接口供电。 |
| 竞技拨键 | 上、下、再回到上，GPIO17/85 分别为 0/1、1/0、0/1。 | 仅读到位置，未映射操作。 |
| 温度和风扇 | CPU、GPU、DDR 初次为 53.9、44.4、42.0 °C，后一次为 53.1、41.6、40.8 °C。三组均无报警。测速引脚配置为 001。 | 引脚未通过现有配置检查，未测出转速。 |
| 亮度 | 双读 2048 一致。向 2047 调整时共 11 包、写入 1 次，回读 `rx=22/4`，`phase=idle stopped=1 rc=5`。已停。 | 旧字段 `verified` 保留上次成功值，无法确定写后实值。新代码仅当首次回读仍为原值时，等 20 毫秒独立复读一次。任何错误均不重发写入。 |
| 电源键 | 两次按下和松开对应一次熄屏与一次唤醒。10 分钟闲置自动熄屏也已观察到。 | 亮屏和休眠是两项不同功能。平台深度休眠仍关闭。 |

管理员使用系统工具保存「永不」后，接口 30、31 返回成功，`sysadminctl -screenLock status` 回读关闭。普通熄屏时 loginwindow 按 INT_MAX 延迟处理，但 MobileKeyBag 唤醒返回 −2，仍需密码。电源键和自动熄屏均对应普通锁定接口 8，闲置时确认调用者为 loginwindow，设备句柄为 −3。苹果菜单手动锁定对应立即锁定接口 32，手动认证通过。

后续代码仅让平台签名的 loginwindow 在正常软件熄屏时读取管理员保存的设备策略。读取后再检查钥匙包状态。已有锁、立即锁定、受保护钥匙包以及登录和解锁处理保持原样。未初始化、校验失败和配置不可用均按立即锁定处理。启用 `--screen-settings` 时会校验新的策略接口。已保存「永不」的机器升级后需要复测普通唤醒、手动锁定和重启持久性。

电池资源只读检查返回 `LP0=-2@-1 ACV=-2@-1`、`drv2=-9 issues=5`。中断冲突位为零，PDC6 版本 3.0、触发位 4、使能位 0。未启动 DSP。下一版 `kern.nxbat_plan` 的 `bcm` 八位依次对应第二行八个资源。0 表示通过，1 缺失，2 记录无效，3 长度，4 保留字节，5 比例参数，6 地址，7 仅供预览的较高时钟域编号。[Linux 分组代码](https://github.com/torvalds/linux/blob/v6.18/drivers/interconnect/qcom/bcm-voter.c)将 VCD 用作排序标签，预览按完整字节分组，资源交接仍执行旧限制。

## 日常镜像的两项菜单

原版 R5 启动包与本机 Data 匹配的新内核在本地组合。菜单只保留 **macOS** 和 **Power off**。使用音量键选择，电源键确认。沿用手动等待和默认关机策略。没有数据初始化、旧分辨率、备用固件或单独的诊断入口。

```sh
python scripts/nx729j-wifi-image.py wifi-wcn7850.img nx729j.macho nx729j-macos.img \
  --kernel-sha256 "$KERNEL_SHA256" --native-hidpi --ssh-on-boot --simple-menu
python scripts/check-nx729j-boot.py nx729j-macos.img
```

唯一的系统项采用 2480×1116 横屏、2× 缩放请求、直触、实体按键、WCN7850 和 SSH 自启。配合下文登录脚本选择实际 2× 模式。日常镜像保持 `adsp=0`，不启用独立 KeyStore 试验和 USB 控制器。菜单变化只需要重新打包。下文涉及多项编号的说明仅适用于旧版完整测试菜单。

### 两项菜单实测与无线回退

2026-12-28 在本机使用[构建 52270139568](https://github.com/GZX0/nx729j-macos/actions/runs/52270139568)和上面的日常参数。已验证仅第 1 项 macOS 和第 2 项 Power off，进入首项后桌面自动连接 2.4 GHz 热点，SSH 可直接登录。关机项未测。启动后未手动改动缩放或共享。

| 检查 | 真机结果 |
| --- | --- |
| 无线与网关 | `dma=2 st=17 ep=110717cb bar=4 mhi=21 err=0`。10 次探测均收到回复，平均 47.7 ms，最高 189.9 ms。短测仍有波动。 |
| 显示与触摸 | 登录代理运行一次并成功退出。CoreGraphics 返回 2480×1116 像素、1240×558 点、2×。触摸阶段 11，坏帧 0。 |
| 存储与电量 | Data 读写错误均为 0。电池通路未启动，未发布 IOPMPowerSource。 |

[构建 52280173873](https://github.com/GZX0/nx729j-macos/actions/runs/52280173873)附加 `--battery online` 时，首次进桌面后有一次卡死，原因未确认。重启后无线显示 `dma=-22 st=-20 ep=00000000 mhi=-11`，扫描数为零。核对该内核与镜像的参数，发现[内置默认值](../package/BootWatchdogPolicy.c)包含 `gpu-pool=0`，旧版[联网电池配置](../package/NxAdspOnline.h)拒绝该键的任何值。[无线初始化](../package/NxWifiAttach.inc)在分配 DMA 内存前就返回了 -22。未启动 ADSP，未采集电量。

联网电池实验使用 `--battery online`，打包时需有 `nx-online-v2:gpu-pool` 标记。新版验收顺序为先复测 Wi-Fi 与 SSH，再确认 `kern.nxbat_start` 可供请求，之后核实电源和带宽条件。此标记只确认参数检查已更新，不能证明 DSP 或电池可用。DSP 和电池发布均需单独手动启动。保留日常镜像以便回退。

### 2026-12-29 合并内核真机记录

[构建 52426386371](https://github.com/GZX0/nx729j-macos/actions/runs/52426386371) 使用内核 `68ef14f`，仍是两项菜单。以下为 `--battery online` 待命模式的记录，未接管 Wi-Fi 供电，也没有启动 ADSP。

| 项目 | 本机结果 |
| --- | --- |
| 自动登录与网络 | 已自动连上 2.4 GHz 热点，SSH 可登录。无线 `dma=2 st=17 mhi=21 err=0`。网关 10 包全收，平均 56.6 ms，最高 186.6 ms。Data 读写错误均为 0。 |
| 内屏 | 2480×1116 像素，1240×558 点，2×。直连电脑时 Type-C 识别 CC2、受电、Rp-3 和 VBUS，数据角色未知，xHCI 未启动，DP 未激活。 |
| 温度 | CPU、GPU、内存三组初次读数分别为 69.7、56.3、55.9 °C。开机负载下降后为 53.5、43.2、41.6 °C。两轮有效，未报阈值告警。尚无持续温控。 |
| 电池 | 7 项资源中 6 项通过，ACV 无效。没有电量或充电数据。后续[校验修改](https://github.com/GZX0/nx729j-macos/commit/683843324669ca6bdf7b16218c6c08f14ff0c088)根据 [SM8550 的固定掩码](https://github.com/torvalds/linux/blob/v6.18/drivers/interconnect/qcom/sm8550.c#L1120)单独处理 ACV，仍检查地址和数据布局。尚未核对真机原始表。 |

本轮亮屏时显示控制器可到达 `gate=ready`。12 个只读快照中 9 个空闲，3 个处于 `stat=5 lanes=1f00`。首次申请读亮度在发包前返回忙。确认仍为零包后，在空闲窗口读到第一个 `0x52` 应答。驱动随后保护停止，记录为 `stopped=1 rc=5 packets=3 writes=0 rx=22/4 len=4 tpg=30006`。未取得双读一致的基准，没有写入亮度，停止操作后重启。

最可能是 MDP 发帧与命令准备或清理重叠。旧快照取自命令结束后，无法确定具体阶段。[后续代码](https://github.com/GZX0/nx729j-macos/commit/f63253af5e3e1c665fe0168da874c1019afa0eec)分别记录 `phase`、`cmd`、`fired` 和事务内的 `txn`。状态 4、5 只允许有界等待，必须空闲且确认 FIFO 归属后才可触发或清理。已在主机模拟第 3 包返回后和第 4 包触发前两种抢占，未编入本次内核。

### 接口方向与扩展坞

同一台设备、同一内核，保持原有 2.4 GHz 热点，通过 SSH 查询 `kern.nxtypec`。插拔由机主操作，未启动 USB 主机或 DP，也没有强制改变供电方向。

| 接线状态 | 观测结果 | 可以确认的范围 |
| --- | --- | --- |
| 首次电脑直连 | CC2，`misc=ab sm=39`，受电，VBUS 存在，Rp-3 | 手机识别到电脑侧供电。没有电流读数。 |
| 无外部电源的 Hub | 6 次中有 5 次 `st=-7`，另一次开路，`sm=c3 misc=82` | 不能确认手机对外供电或 Hub 枚举。 |
| 接口空置 | 连续 9 次 `st=-7`，后一次开路，`sm=c2 misc=82` | 空口也能复现，单凭此错误无法判断是否接了 Hub。 |
| 再次电脑直连 | CC1，`misc=a9 sm=39`，受电，VBUS 存在，Rp-3。偶发一次 `st=-4`，随后恢复 | 两种方向都能识别受电。数据角色未知，未验证 USB 传输或实际充电。 |

在该时段，侧键也记录到一次读取失败，后续轮询正常。两个采样通道的 APID 不同，事件之间的关联尚未证实。新代码只在比较失败时输出首个变化字段与两次未经确认的数值，SPMI 失败则记录原始状态、APID、PPID 和寄存器地址。数据均来自原有查询，未增加轮询次数。不能把变化中的值用于启动控制器。

Wi-Fi 和 SSH 经重启、自动熄屏、接 Hub、空口和再直连均可用，质量有波动。电脑到手机一组丢 5/24 包，再直连后丢 3/10 包。手机到网关先有 10 包全收，另两组各 30 包丢 6 包和 10 包。抽样信号约 −29 dBm，频道 1，电脑上行频道 52，期间无线驱动扫描计数维持 10，DMA 失败数为 0。当前数据不足以判断是热点共存、节能、重试还是驱动调度引起。保留热点配置，后续按相同方向、包长和采样窗口对照。

### 无线链路复测

沿用 2.4 GHz 热点，未改变信道、节能、中断或扫描设置。当前可以自动连接，SSH 可用于在线开发。间歇性丢包保留为待查项，先推进电池和 USB-C。

| 发起端与目标 | 成功回复 | 成功回复的延迟 |
| --- | --- | --- |
| 手机到网关，连续两组短测 | 各 6/7 | 均值分别为 108.7、44.9 ms |
| 手机到网关，随后复测 | 30/30 | 均值 39.4 ms，最大值 98.4 ms |
| 电脑到手机，间隔约 1 秒 | 29/30 | 中位数 40 ms，95 分位 97 ms，另有一次 4 秒超时 |
| 电脑到手机，间隔参数 443 / 641 ms | 44/44、48/48 | 中位数分别为 35、36 ms，95 分位分别为 76、97 ms |

SSH 对照中，接收队列边界丢包、无接收缓冲区、输入阻塞均读到 0，发送拒绝累计 9 次，前后未增加。扫描计数保持 12，信号约 −29 dBm。日志有去重和分时采样，无法逐包定位。最后两组按假设周期 100 TU（102.4 ms）计算，发送相位集中度约 0.09、0.03，估算回复相位集中度约 0.85、0.83。用 100 ms 对照，回复集中度约 0.04、0.05。此现象不能区分热点分时、终端节能或其他周期调度，实际信标间隔还未读到。

### 锁屏设置读写

当前为同一 `68ef14f` 内核的两项菜单版，打包选项为 `--simple-menu --native-hidpi --ssh-on-boot --keystore`，不启用 DSP。仅写入启动槽 `boot_a`，保留现有 Data 和账户。首次注册后系统在 Data 新建身份文件，已检查属性，未读取内容。刷回旧版不会自动删除此文件。

1. 设置页由空白恢复为正常显示。服务阶段从 0 到 3，系统注册一个 AppleKeyStore 实例，读取配置的接口 31 成功。
2. 选择「永不」并确认后仍返回「立即」。写入接口 30 共 4 次返回 `0xe00002c7`，此版本驱动将其定义为不支持。系统工具回读为立即，短按唤醒仍需输入密码。自动熄屏保持 10 分钟。
3. [配置适配器](../scripts/nx729j-screen-settings.py)仅供下一轮主动选择的内核实验。默认关闭。仅当手动构建目标为 `kernel` 且选择 `screen_settings` 时启用。本地从固定版本生成编译副本，上游源码不变。构建报告中的 `nx729j_screen_settings` 用于核对实验是否进入内核。
4. [配置写入](../package/NxScreenSettings.inc)仅面向有系统管理员权限、平台签名、对应签名标识和管理配置权限的系统工具。外部传来的不透明字段不参与授权。只允许设备范围内的「立即」和「永不」。不更改手动锁定、登录、解锁和账户密码处理。普通图形界面没有自动获得该权限。
5. [独立存储](../package/NxScreenStore.h)限定当前 Data，使用 root 独占的 16 字节记录。写入后同步、关闭、再打开并比对。读取异常按立即处理。若写入后同步或关闭失败，当次启动保留立即，直至再次成功保存。磁盘可能已有部分或全部更新，需重新核对，未实现跨断电事务回滚。

本轮本地回归共 297 项通过。主机已用模拟文件系统测试保存、读回、拒绝错误权限、设备变更及读写异常。真机仍要验证调用进程权限、写入后立即读回、重启持久性和实际熄屏唤醒。手动锁定必须仍要求认证。系统设置里的保存操作单独验收。

后续合并测试共 345 项通过。通过 SSH 核实原系统 `/usr/sbin/sysadminctl` 的签名标识为 `com.apple.sysadminctl`，含 `com.apple.private.admin.writeconfig`。现有内核的写入接口仍返回不支持。新构建的本地打包参数为 `--simple-menu --native-hidpi --ssh-on-boot --keystore --screen-settings`。最后一项检查两个写入和读取符号、存储路径与权限名，不会改变启动参数或用户设置。

### 电源键与显示器唤醒

在两项菜单日常版，系统设为闲置 10 分钟关闭显示器、关闭系统休眠。通过 SSH 读取 `sysctl -n kern.nxinput`，看到 `display off` 从 0 变为 1、`blank` 从 0 变为 1，期间 `reports` 一直是 2。SSH 保持连接。这能确认系统已提交空白帧，面板实际供电和电源键动作要另测。

2026-12-29，日常版开机约 13 小时 49 分钟后，手机仍可通过 SSH 登录。机主在闲置熄屏后只按了一次电源键，确认画面恢复。驱动的按键上报数从 2 到 4，`display off` 从 1 到 0，触摸帧数保持 86，Data 读写错误均为 0。亮屏后机主分别试了短按和长按，都未实现主动熄屏。后续仍由闲置超时熄屏。保留原有唤醒 HID 路径，不启用深度休眠。

[68ef14f](https://github.com/GZX0/nx729j-macos/commit/68ef14fd3bf0be8c46c7210aee9822f5ea4ed1ff) 在 `kern.nxinput` 中追加 `power down=… up=… sleep_taps=…`。前两项为去抖后的状态变化次数，丢失采样时也可能触发保护性松开。第三项只统计亮屏时 30 至 500 毫秒内完成的短按。放开前熄屏、混合音量键、上报错误和采样中断都会取消本次请求。驱动保留全部原始 HID 路径，`kern.nxtaps` 只读序号一秒后失效。

登录用户可选用[显示电源键助手](../scripts/nx729j-display-key.c)。它检查当前控制台用户，每 150 毫秒读取一次序号，得到新请求后再等 100 毫秒核对，调用一次 `/usr/bin/pmset displaysleepnow`。不使用输入监控，不读键盘，不改锁屏密码、系统睡眠或面板亮度。旧内核无对应节点时自动退出。在合并内核上已验证签名和启动，重启后登录项仍运行。

单次按键对照中，音量加减各一次，系统各显示一次音量提示，同时短按两键弹出辅助功能面板。计数为两次按下、两次松开和一次快捷键。亮屏短按电源键后熄屏，再按唤醒，屏幕可见辅助功能键盘。两次按下、两次松开、一次熄屏请求，`blank=1 off=0`，按键试验期间未读错。长按菜单、面板断电和系统深度休眠仍待验证。触控累计 654 帧，坏帧为 0。

在开发机用 Zig 0.14.1 构建。也可用 macOS 的 clang 编译相同源文件。只传输生成的程序和 [登录脚本](../scripts/nx729j-login-key.sh)，放在手机端同一目录。

```sh
zig cc -std=c11 -O2 -target aarch64-macos scripts/nx729j-display-key.c -o nx729j-display-key
```

在手机端以桌面用户运行以下命令。只有 `check` 显示 `kern.nxtaps=supported` 且当前用户拥有桌面时才会安装。

```sh
codesign --verify ./nx729j-display-key
sh nx729j-login-key.sh check
sh nx729j-login-key.sh install
launchctl print "gui/$(id -u)/local.nx729j.displaykey" | grep 'state ='
```

验证单按熄屏后 SSH 仍在线，再短按一次点亮。点亮不能触发第二次熄屏。音量键和双键辅助键盘应保持原有功能。若需撤回，执行 `sh "$HOME/Library/Application Support/NX729J/DisplayKey/login.sh" remove`。该命令只移除本助手，保留缩放登录项。

### PM8550B 供电路径与充电阶段

主机已模拟验证，待真机确认。保留现有两项菜单、KeyStore 和 SSH，保持 `adsp=0 usb=0`。设备端管理员执行一次 `sh scripts/nx729j-hardware.sh charge`，或 `sysctl -w kern.nxprobe=8` 后读 `sysctl -n kern.nxcharge`。电脑端 `python scripts/nx729j-live.py --ssh USER@HOST --hardware charge` 仅读上次缓存，拔插后需重新采样。普通读取不访问硬件。

[充电状态读取](../package/NxScpq.h)沿用 Type-C 的 EE0 只读通道。根据[设备树](https://github.com/torvalds/linux/blob/v6.18/arch/arm64/boot/dts/qcom/pm8550b.dtsi#L35-L60)及 [Kohala 页类型](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/pmic_devices/common/src/hw_module_type.h#L134-L141)，双读 SID 7 的型号、CHGR、DCDC、USBIN 类型和状态。只发读命令，保持电流限制、充电策略、旁路、VBUS 和中断锁存不变。一次超时会停用该组观察通道直至重启。

| 字段 | 判断范围 |
| --- | --- |
| `st=2` | 两轮 26 次读取一致。负值时仅保留失败位置。−2 表示映射不可用，−3 超时，−4 通道报错，−5 型号不符，−6 无效字节，−7 采样变化，−8 观察通道忙或停用。 |
| `phase` | [CHGR 0x2606](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_chgr.c#L267-L323) 低三位表示抑制、涓流、预充、主充、降流、终止、暂停或停用。位 3 为 PK 过流，位 4 为电池过压，位 5 为安全定时器到期，任一置位均报告故障。位 6 未确认。 |
| `path` | [DCDC 0x270b](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_dcdc.c#L158-L171) 与 CHGR 输入有效位、[USBIN 0x2910](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Include/api/pmic/pm/pm_scpq_usb.h#L39-L51) 一致时，才区分 USB 与电池供电。冲突时保留 unknown。 |
| `en`、`ibat` | 0x2607 充电使能状态与 0x260a 电流标志。后者低两位表示零电流和强制零电流。没有实际电流值。 |

USB 供电时电池也可能未在充电。此读数不能证明充电功率、剩余容量或旁路策略，不能据此发布系统电量或对外送电。红魔的[外部电量计](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/docs/BYPASS_CHARGING_REVERSE_ENG.md)仍走 ADSP。后续源码加入独立的[限流监测](nx729j-sensors.md#电池限流监测)。仅显式 `kern.nxprobe=16` 才查询 SID 7 的 BCL，SSH 的 `--hardware bcl` 只复算缓存。子型号和双电芯换算尚未实测，不启用监测器。

[Type-C 状态](../package/NxTypeC.h)对稳定读到的 [VCONN 过流位](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/scpq/src/pm_scpq_typec.c#L99-L104)显示 `vconn_oc=1`，拒绝推断角色或读取中继。此前直连 `a9/ab` 与开路 `82` 均未置位。Hub 接入时的变化仍待查。

### 芯片温度与电池资源

对应[合并构建](https://github.com/GZX0/nx729j-macos/actions/runs/52426386371)。手机端用 `sudo sh scripts/nx729j-hardware.sh temp` 触发一次 TSENS 只读采样。以普通用户读取 `sysctl -n kern.nxtemp` 或在电脑上用 `python scripts/nx729j-live.py --ssh USER@HOST --temperature` 查看上次缓存。普通读取不会重复采集。采样失败会丢弃本次缓存。

按红魔设备树，仅读取已启用的 CPU、GPU 和 DDR 通道。检查 TSENS 版本、传感器有效位和前后控制字，拒绝总线全 1 或越界的温度。原始单位为十分之一摄氏度，`cpu` 和 `gpu` 各为本轮所在组最高读数。缺失时为 `na`，`partial` 表示部分通道未通过检查。只读温度无法提供风扇调节或持续过热保护，也不能代替电池温度。

在联网电池模式下，交接前会重读 XO、LCX、LMX、LP0、SH0、MC0 和 ACV，资源缺失或无效时在接管无线供电前中止。可通过 `kern.nxbat_db` 查看资源清单。资源存在仍需核对 XO 使能、带宽请求和 PDC6，不能据此启动 DSP。

隔离启动和延后启动都会在固件读取后用新的 cmd-db 副本复核上述七项。新增的清单检查失败会报告预检阶段 `-6`，缺项返回 `-ENOENT`，异常或地址冲突返回 `-EINVAL`。此时不发布供电地址，也不进入 SMEM、AOP 写入、中断设置或 PAS。只读模式 `adsp=3` 保持原有行为。

### 电池启动路径与中断恢复

新版 HyperOS4 的 `vendor_boot.img` 有 7 份基础设备树。运行 [离线检查器](../scripts/nx729j-adsp-irqs.py) 的命令为 `python scripts/nx729j-adsp-irqs.py path/to/images/vendor_boot.img`。7 份均通过。看门狗接 PDC 6 上升沿，经 SPI 486 到 GIC 中断 518。IPCC 走 SPI 229，LPASS 的 GLINK 与 SMP2P 分别用信号 0 和 2。SMEM 入站 443、出站 429。按名称核实 fatal、ready、handover、stop-ack 和 shutdown-ack 分别在位 0、1、2、3、7。该检查未叠加 DTBO，不能确认 PDC 配置、GIC 归属或运行时中断。

新增 [带宽计算](../package/NxAdspPlan.h) 和 `kern.nxbat_plan`，与原来的 `kern.nxbat_db` 共用一份只读资源表。新内核上可以执行 `python scripts/nx729j-live.py --ssh USER@HOST --battery plan`。程序只返回数值和固定字段，无需启动 ADSP。

| 输出 | 含义 |
| --- | --- |
| `xo` | [RPMh 时钟](https://github.com/torvalds/linux/blob/v6.18/drivers/clk/qcom/clk-rpmh.c)中 XO 的目标值 3，无法验证为 −1 |
| `lcx`、`lmx` | 两个索引依次对应厂商的 0x180 请求和[主线代理电源域](https://github.com/torvalds/linux/blob/v6.18/drivers/remoteproc/qcom_q6v5_pas.c)的最高档。−1 表示资源无效或不能满足请求 |
| `LP0`、`SH0`、`MC0`、`ACV` | [ADSP 到内存](https://github.com/torvalds/linux/blob/v6.18/drivers/remoteproc/qcom_q6v5.c)所需的带宽资源 |
| `CE0`、`SN3`、`SN0`、`SH1` | [SCM 调用](https://github.com/torvalds/linux/blob/v6.18/drivers/firmware/qcom/qcom_scm.c)所用的另一条路径，还共用 SH0、MC0、ACV。最新源码用这四项复核红魔的完整时钟域分组 |

每项带宽以 `Y@VCD` 表示峰值编码和时钟域编号。按 [SM8550](https://github.com/torvalds/linux/blob/v6.18/drivers/interconnect/qcom/sm8550.c) 和 [BCM 算法](https://github.com/torvalds/linux/blob/v6.18/drivers/interconnect/qcom/bcm-voter.c)计算单个零平均、最大峰值请求。ACV 和 SH1 使用固定掩码 8 和 1。缺项为 `-1@-1`，无效为 `-2@-1`。计算拒绝地址重用、未知数据布局和越界域号。保留此前对无线交接的七项检查。新接口始终标记 `applied=0`，没有提交带宽或时钟请求。仍须解决共享资源的归属、按域提交与撤销、看门狗处理和异常恢复，不能据此直接启动 DSP。

[SMP2P 处理](../package/QcomSmp2p.c)在启动前只观察状态。遇到非零值后，随后归零也无法覆盖已有证据。启动后固定已公布的 `slave-kernel` 槽位。头部异常、槽位消失或迁移时，暂停处理 GLINK，撤回电池和端口缓存并取消尚未发出的 UCSI 请求。收到原槽位的有效通知后才继续。若异常发生在两轮采样之间，等下一次完整采样。若有电池 GET 或 UCSI 请求在途，相应协议停止，避免误收迟到的回复。单次坏读不会触发 DSP 关机。主机已模拟这些路径，真机仍未启动 DSP。

#### LPASS 与 SCM 的交接

[交接代码](../package/NxAdspRequests.h)按本机 cmd-db 的 ARC、BCM 地址核对请求。现有 `kern.nxbat_bw` 也会在预览时校验分批和响应字段，输出不含地址或载荷。没有读写 TCS。按 [Linux bcm-voter.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/interconnect/qcom/bcm-voter.c#L127-L194)、[tcs.h](https://github.com/gregkh/linux/blob/v6.18.66/include/soc/qcom/tcs.h#L66-L77) 和 [rpmh-rsc.c](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c#L495-L522)，X 占位 14–27，Y 占位 0–13。即使撤销整组的最后一项也要设置提交位。原厂 DRV2 的 BCM 节点没有覆盖 `qcom,tcs-wait`。按主线默认值，活动批次仅在每个域的尾项通过 MSGID 请求回执。这个标志和控制器的等待掩码是不同字段。

[离线测试](../tests/nx729j_adsp_bandwidth.cpp)使用实机域标签和合成的其他客户请求。两个路径一起申请时，八项分成 3、4、1 条，回执掩码依次为 5、14、1。上电次序为带宽、LCX、LMX、XO。正常交接先撤销 XO、LCX、LMX，再释放带宽，同时保留其他客户的原请求。单次操作只允许增加或减少。只有确认下一批尚未发出、先前各批都已完成并且始终持有同一组资源，才会逆序恢复已完成的批次。触发后失去回执、归属变化或回退失败时停止。

实机没有可核实的 AP 原始请求清单。空闲 TCS、PMIC 聚合输出、固件遗留的命令都不足以重建这个清单。新交接逻辑尚未接入硬件写入。高编号域按[完整的红魔标签表](nx729j-pdc-next.md)复核，PDC6 仍需独立确认。不能把模拟用的空闲值作为实机初值。

#### TCS1 清理和看门狗

无线封存与 DSP 真正提交之间存在时间差。[TCS1 事务](../package/AdspProbe.cpp)在准备、触发前、完成和退出时重新双读三组活动槽位。要求相邻 TCS0 和 TCS2 一直空闲，等待掩码保持各自的原值。允许实机见到的 1 和 7，不修改相邻槽位。原本屏蔽的待处理中断也必须保持一致。中断例程在写共享使能字前复核回执归属和两次读取，出现冲突时停止此次操作。这个检查可以发现变化，不能代替独占资源的交接。只读调查仍限制在原来的 4 KiB 映射内。

[ADSP 电源事务](../package/AdspProbe.cpp)只使用 TCS1。原来的三项只读调查保持原范围，全 1 回读改报未知。实际发起事务前，还要求控制位、等待掩码、命令使能和本槽中断均已清空。核对两条供电请求的地址、数据和命令，再发触发信号。完成时先核对本槽中断、两条命令完成位和掩码，依次撤销触发和活动状态，清除本槽命令和等待掩码，最后仅确认自己的中断。遇到回读失败、其他中断抢占或超时，禁止重用未完成的事务。参见 [Linux RPMh RSC](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c) 和[模拟丢写测试](../tests/nx729j_adsp_power.cpp)。真实硬件的寄存器回读尚未核验。

[看门狗](../package/NxAdspWatchdog.h)按 [Linux PDC](https://github.com/gregkh/linux/blob/v6.18.66/drivers/irqchip/qcom-pdc.c) 的 3.2 版本分界解码使能位。已经接入[启动线程](../package/AdspProbe.cpp)，尚未上机。当前日常配置 `adsp=0` 不会挂接中断。独立查询仅读取配置，不改变触发极性。

早前真机读到 PDC 3.0、触发位 4、使能位 0。当前准入会拒绝该组合。3.0 需要保护与其他 31 路共用的使能字。Linux 在屏蔽父中断后修改类型并清除可能出现的伪边沿。没有引脚和共享字的独占交接时，不写 PDC 或清除任何边沿。

红魔 A17 的 [PDC 驱动校验](../scripts/nx729j_ramdisk.py)和[设备树核对](../scripts/nx729j-io-wiring.py)还确认了第二处共享配置。7 份基础树均给出第二段资源 `0x174000f0 + 0x64`，无 `qcom,scm-spi-cfg`，第 14 号覆盖树未更改此路径。原厂 `qcom_pdc_gic_set_type` 用 SPI 编号 486 选择偏移 `0x3c` 的第 6 位。对上升沿，PDC 触发配置应为 6，第二处应为 0，GIC 类型应为 1。三项要分别检查。

新版手动 `kern.nxprobe=7` 在 3.0 上双读两处，`kern.nxpdc6` 仅增加 `spi_level` 一位。旧版输出缺少该位时状态未知。现有真机记录没有第二处读数。在启动路径中，只有已使能且配置字恰为 6，才额外映射第二处核对边沿。读数变化、全 1、无法映射或电平模式都不放行。即便为 0 也可能受访问限制，仍须独占交接。模拟切换同样要求已有边沿，未提供第二处写入功能。

[PDC 3.0 的切换顺序](../package/NxPdc3.h)只在模拟总线上测试。要求 DSP 停止、GIC 518 已独占且屏蔽、线路安静、使能组由同一个持有者保护。仅允许从原始配置字 4、未使能转为上升沿 6，随后置使能位。正常退出时重新读取使能字，只清位 6，再恢复电平模式。期间若发生归属变化、未确认写入或疑似伪中断，立即停止，不重试、不清中断。新查询中的 `v30_reset=1` 只代表原始字适合这套时序，不表示取得所有权。硬件查询仍然只读，`applied=0`。

看门狗中断只锁存一次故障并唤醒线程。若复位成功与中断同时发生，先登记已启动的镜像，再执行逆序停止。故障优先于 SMP2P 就绪、供电交接和 GLINK 客户端。退出时屏蔽自己注册的中断，清理期间的边沿不作为停止确认。已模拟注册期间中断、同批就绪与故障、退出时屏蔽失败、认证和关停失败。

### 下一版按需硬件查询

2026-12-29 在现有两项菜单、启用 KeyStore 的手机上经 SSH 间隔约 8 分钟复查。触控从 2287 帧增至 2440 帧，两次坏帧和显示错误均为 0。按键有效采样从 881533 增至 924124，累计读取失败仍为 1。电源按下和松开各增加 1 次，熄屏请求累计仍为 1。此计数无法证明每次按压均触发了熄屏。自动熄屏仍为 10 分钟。当前内核没有下表新增接口，`kern.nxbat_start=0`，没有电量样本。

下表适用于下次合并内核。手机端使用管理员身份执行 `sh scripts/nx729j-hardware.sh 操作名`，也可在已授权的 SSH 会话内执行。电脑端用 `python scripts/nx729j-live.py --ssh USER@HOST` 加表中参数查看缓存。旧内核只更新工具无法读到新寄存器。各操作互相独立，不会修改供电、启动 DSP、注册中断或发送按键。

| 操作名 | 电脑端读取参数 | 检查内容 |
| --- | --- | --- |
| `adsp` | `--hardware adsp` | 前后对照 RSC、IPCC 和看门狗三路 GIC 状态，双读 DRV2 当前三个活动槽。此操作不映射 PDC。 |
| `adsp` 同时列出 | `--battery plan` 和 `--battery bandwidth` 分开读 | 解析 cmd-db 副本，预览 LPASS、SCM 和合并请求。每批最多 4 条，同一时钟域不拆批。分组过宽为 −2，元数据不可用为 −1。 |
| `pdc` | `--hardware pdc` | 仅在看门狗中断可见且空闲时，单独双读 PDC6。版本限 3.x。3.2 起读配置位 3，之前读使能组的位 6。3.0 额外读 SPI486 类型，不输出相邻线路。 |
| `game` | `--hardware game` | [竞技拨键](../package/NxGameSwitch.h)读取 GPIO17、85。至少 50 毫秒内分 6 次核对。稳定的 0/1 对应向上，1/0 对应向下。配置、接点或状态不确定时返回未知。未绑定快捷操作。 |

[离线核对](../scripts/nx729j-adsp-irqs.py)在 HyperOS4 的 7 份基础设备树均确认应用处理器使用 DRV2，基址为 `0x17a20000`，TCS 偏移 `0xd00`，中断为 SPI 5。ADSP 的 `xo` 和 PCIe0 的 `pcie_ref_clk_src` 指向同一 RPMh 时钟 0。两个供电请求分别指向 `lcx.lvl`、`lmx.lvl`，请求均为 0x180。静态设备树不能给出运行时的其他使用者或供电档位。

[中断检查](../patches/nx729j-armcpu.patch)的 `conflict`、`unknown` 从低到高分别表示 GIC 37、261、518。已注册、已使能、待处理或正在服务时标为冲突。无法确认 Group 1 时标为未知。初始要求三个注册空位，每装好一路递减。系统处于休眠切换或读数改变时拒绝检查。交接 Wi-Fi 之前和固件等待后分别双读 PDC6，要求 `type_bits=6 enable_bit=1`。快照没有预留中断。零值也可能是访问受限。

在后续本地源码中，[按键](../package/ButtonProbe.cpp)只链接红魔轮询入口，不含平板的 PDC1 写入和 PMIC 中断清理。[启动路径](../package/AdspProbe.cpp)使用独立的中断注册函数，避免通用路径自动选取其他核心。三路先屏蔽注册并确认都指向启动核心，保持其他设备的中断分配。随后依次开启看门狗、IPCC、RSC，每步复核全部中断的边沿或电平配置、启用状态和 PDC6。退出时回读 INTID 518，若仍有待处理中断，不确认看门狗已退出。处理函数与映射保留至重启。此流程通过主机模拟，尚未刷机。实机 PDC6 类型为 4 且未启用，[共享使能字控制](../package/NxPdc3.h)仅做模拟，不能在缺少独占权时改写。

[共享请求模型](../package/NxAdspBandwidth.h)按 [Linux 时钟](https://github.com/torvalds/linux/blob/v6.18/drivers/clk/qcom/clk-rpmh.c)合并普通和仅活动时钟请求，按[电源域](https://github.com/torvalds/linux/blob/v6.18/drivers/pmdomain/qcom/rpmhpd.c)保留其他用户的供电下限。模拟交接或退出时，若缺少任一相关基线，返回 −3 并丢弃整组结果。该模型没有接入硬件写入。实际基线、PDC6 继承状态、带宽及异常恢复仍需确认。不要依据 `applied=0` 的预览启动 DSP。

### USB 输入与电池电流

以下接口属于待上机的新源码。只有在联网电池配置已手动启动、PMIC 服务在线、完成一轮六项读取并处于空闲窗口时，才允许管理员请求一组 USB 输入读数。没有后台轮询或自动启动。输入采样与 UCSI 互斥。

- `sudo sh scripts/nx729j-hardware.sh input` 在同一会话等候可用窗口，向 `kern.nxusbinput_query` 提交一次请求。只接受下一代完整结果。
- `sysctl -n kern.nxusbinput` 或 `python scripts/nx729j-live.py --ssh USER@HOST --battery input` 只查看缓存。新鲜结果包含输入电压 `uv` 和有符号输入电流 `ua`，单位分别为微伏和微安。从较早的电压回包起 4 秒失效。链路、超时、协议、发送错误分别对应 `err=1/2/3/4`。
- [USB 输入采样](../package/NxUsbInput.h)依据 [qcom_battmgr](https://github.com/gregkh/linux/blob/v6.18.66/drivers/power/supply/qcom_battmgr.c) 的 USB GET 0x32，仅查询 ID 1 和 3。ID 0 留给原有电池轮询。UCSI、Alt Mode 或 USB 状态变化会撤回旧值。在途请求中断或超时后停用本类查询，防止迟到的回复污染下一次采样。没有向控制器发送充电设置、限流或供电切换命令。

`kern.nxbat` 中的电压和电流测量电池侧。[红魔 Linux 的旁路供电记录](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/docs/BYPASS_CHARGING_REVERSE_ENG.md)显示，USB 可以在电池电流为零时继续供电。两次 GET 有时间差，不能据此确认 PD 合同、充电方向或直供状态。

### 硬件控制版本

[84d6c6a](https://github.com/GZX0/nx729j-macos/commit/84d6c6aef498d64fb836c88b4b32b67af3fbcc52) 单独识别显示 AHB 自动门控。进入 DSI 事务前，若只有 [MDP 正在发帧](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8550/blob/0241347436d48df011e2a6f6fe2d8740c26a379c/vendor/qcom/opensource/display-drivers/msm/dsi/dsi_ctrl_hw_cmn.c#L1871-L1885)，最多等待 340 次、每次 50 微秒。每次重查时钟及总线状态，遇到其他占用或错误就退出，不改时钟。操作步骤见下文硬件测试。

在手机上经 SSH 执行 `sudo sh scripts/nx729j-hardware.sh port`，对比电脑直连和接扩展坞时的 `peer`、`src`、`eusb` 和 `rep`。命令只读取 PM8550B，不给 VBUS 加电或启动 xHCI。USB-C 数据角色需要 UCSI 提供同一代、前后一致的状态。仅有 CC 或电源信息不能证明 USB 主机可用。

`sysctl -n kern.nxalt` 只看 PMIC 通道已经收到的端口 0 通知。参照 [SM8550 Alt Mode 协议](https://github.com/torvalds/linux/blob/v6.18/drivers/soc/qcom/pmic_glink_altmode.c)，记录方向、SVID、mux、引脚和 HPD。不发送订阅或应答，也不驱动 AUX。通道未开启为 `offline`，尚未收到通知为 `no-events`，超过 30 秒的旧通知为 `expired`。这些状态均不能排除接有显示器。

电池测试先读 `sysctl kern.nxbat_start kern.nxbat kern.nxbat_publish`。只有按下文联网流程启动 ADSP，且电量、USB、状态、电压、电流和温度六项均可信时，发布状态才会变成 1。此时可按需执行 `sudo sysctl -w kern.nxbat_publish=1`，状态 2 表示等待不同采样轮次，3 表示已发布。用 `pmset -g batt` 对照实测。执行 `sudo sysctl -w kern.nxbat_publish=0` 可撤回电源服务，状态 4 表示撤回中，5 表示本轮结束。该操作不调节充电参数。若测试中断，同一两项菜单重进 macOS 后立即读 `sysctl -n kern.nxprevbat`。

### 两项菜单版的在线验证

使用 Wi-Fi 登录，手机仍接电脑时先执行一次 `sudo sh scripts/nx729j-hardware.sh port`。保持 SSH 可用，接入扩展坞或 USB-C 显示器后再次执行。除端口快照外，脚本还统计 AppleUSBXHCI、IOUSBHostDevice 和 IOUSBHostInterface 的匹配数量，过滤设备名称。系统无法查询时返回 `unknown`。主机控制器、设备枚举和显示输出分别验证。外接供电的显示器和电脑都有可能让手机处于受电状态。

按下表区分新内核和后续源码，避免把尚未编入的接口当成真机故障。

| 版本 | 项目 | 范围 |
| --- | --- | --- |
| [d6affc4](https://github.com/GZX0/nx729j-macos/commit/d6affc45a0fa8d04903a4ddc4626f2403b1c8e11) | 硬件亮度和 Type-C | 识别 GCC 自动门控，观察 CC、eUSB2、DP 通知。亮度动作必须手动触发。 |
| d6affc4 | `--battery service` | 读采样与发布状态。不发起 DSP 启动，不启动电源服务。 |
| 后续源码 | `kern.nxpanel` 的 `cfg`、`cfg2` | 按 [SM8550 MDSS 电源域定义](https://github.com/torvalds/linux/blob/v6.18/drivers/clk/qcom/dispcc-sm8550.c#L1626-L1633) 和 [上电完成位](https://github.com/torvalds/linux/blob/v6.18/drivers/clk/qcom/gdsc.c#L60-L84)，在时钟采样前后查 0x9004。只有两次均完成上电且未报告掉电，才访问 DSI。 |
| 后续源码 | `kern.nxtypec` 的 `ccmode`、`term` | 按 [PMIC Type-C 状态掩码](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c#L24-L59) 解码 CC 电阻，不改变供电和数据角色判断。 |
| 后续源码 | `sysctl -n kern.nxbat_db` 或 `--battery resources` | 只读固件资源表中的 XO、LCX、LMX、LP0、SH0、MC0、ACV。首次读取缓存检查结果。资源存在不能证明已供电、已分配带宽或 PDC6 已就绪。 |
| 后续源码 | `sysctl -n kern.nxbat_plan` 或 `--battery plan` | 比对两档电源域索引、XO 和两条内存带宽路径。仅计算，不向硬件提交。 |
| 后续源码 | `kern.nxusbinput` 或 `--battery input` | 读取[USB 输入采样](#usb-输入与电池电流)缓存。独立于电池电压、电流和 PD 协商。 |
| 后续源码 | `kern.nxfan` | 读取[测速引脚](nx729j-fan.md)缓存。只有管理员显式请求才采样，不启动风扇。 |

在旧内核上，手机直连电脑时识别出 CC2、受电角色和 VBUS。macOS 上述三类 USB 计数均为 0。GT9916R 直触服务 1 个，IOHIDInterface 3 个。没有 IOPMPowerSource、环境光传感器或蓝牙 UART 传输服务。系统显示了 IOBluetoothHCIController 类，尚不能证明控制器已加载固件。

## 原生横屏、硬件亮度与 Type-C

以下多项菜单仅用于回顾早期试验。日常使用按[两项菜单](#日常镜像的两项菜单)打包。

原 R5 的第 2 项在手机上报告 `/chosen/display-scale=2`。CoreGraphics 返回 1760×792 像素、1760×792 点，AppKit 的 backingScaleFactor 为 1。仅凭启动参数无法确认实际缩放。新菜单将所有横屏项改成 2480×1116，按 [RM692H0 的 157×71 mm 面板尺寸](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/patches/0005-drm-panel-rm692e5-add-nx729j-rm692h0-support.patch#L394-L395)发布约 400 DPI。触控沿用原来的坐标轴和归一化范围。新参数须在真机复核。

以原版 R5 私有启动包和与本机 Data 匹配的[新内核](https://github.com/GZX0/nx729j-macos/actions/runs/52270139568)为输入。本次内核构建对应提交 `0ed6a84`，在 macOS 15 上完成。请使用本页配套的最新打包脚本，旧版命令行会漏传 `--native-hidpi`。脚本拒绝覆盖已有镜像。不要对 SSH 测试版或其他变体重复打包。

```sh
python scripts/nx729j-wifi-image.py wifi-wcn7850.img nx729j.macho nx729j-native.img \
  --kernel-sha256 "$KERNEL_SHA256" --battery online --keystore --ssh-on-boot --native-hidpi
python scripts/check-nx729j-boot.py nx729j-native.img
```

| 项目 | 用途 |
| --- | --- |
| 1 | 保留竖屏对照 |
| 2 | 日常联网，原生横屏，请求 2×，SSH 自启 |
| 3 | 同一横屏和联网配置，请求 1× |
| 4 | 备用 Linux 无线固件 |
| 5 | 原生 2×，SSH 自启，电池需手动采样 |
| 6 | 原生 2×，SSH 自启，额外开启 AppleKeyStore 注册测试 |
| 7 | 关机，默认项 |

以下命令在手机的终端或已验证的 SSH 会话中执行。先用登录用户运行 `osascript -l JavaScript scripts/nx729j-display.js status`。2× 应报告 `points=1240x558 pixels=2480x1116 scale=2`。1× 的两组尺寸都是 2480×1116。将 `status` 改为 `2x` 或 `1x` 只请求已有的同刷新率模式。脚本拒绝多屏、重复匹配和缺少原生回退模式的设备，未安装显示器覆盖文件。切换后需再次查状态，检查四角点按和键盘。系统列出的额定刷新率不能证明面板实际帧率。

### 账户登录时选择原生缩放

本次实机选择第 2 项后，Wi-Fi 和 SSH 可访问。首次查询为 2480×1116 像素、2480×1116 点、1×，系统同时提供原生的 1× 和 2×。通过 CoreGraphics 切到 2× 后实测为 2480×1116 像素、1240×558 点。已确认文字大小和触控位置合适。

如需自动选择缩放，将 [登录脚本](../scripts/nx729j-login-scale.sh) 和 [显示脚本](../scripts/nx729j-display.js) 放在同一目录。以已登录图形桌面的用户执行，勿用 sudo。

```sh
sh nx729j-login-scale.sh install
launchctl print "gui/$(id -u)/local.nx729j.scale"
osascript -l JavaScript nx729j-display.js status
```

当前用户的 LaunchAgent 在图形登录时运行一次，退出码 0 表示已完成或当前启动项不匹配。原生横屏要求 `nx-panel=4 nx-touch=2`，根据 `offline-legacy-unit-scale` 选择 2× 或 1×，不会修改竖屏和旧的低分辨率启动项。安装后首次运行已退出 0，回读为 2×。下一次完整登录仍需复核。移除命令为 `sh "$HOME/Library/Application Support/NX729J/Scale/login.sh" remove`，不会重设当前桌面的显示模式。

### SSH 在线调试范围

目前的 NX729J 镜像把板级代码链接到 XNU 中，控制器、总线和电源管理逻辑随内核启动。用户态脚本可以从电脑通过已有的 SSH 会话临时运行，无需写入系统卷。新驱动入口首次使用要合并编译并重启一次。之后在已提供的参数范围内调试，不必为每个测试值重新构建。

| 能力 | 已运行的 `68ef14f` | 下一次合并后的计划 |
| --- | --- | --- |
| 侧键、触摸、温度 | 读取 `kern.nxinput` 计数，`temp` 发起一次新采样，`kern.nxtemp` 只读上次结果 | 保留现有接口 |
| 亮度 | 只看面板状态。该内核双读未完成，不再重复触发调光 | 通过双读后允许指定单次硬件步长，调后核对读回值 |
| 电池 | 当前锁屏设置版的 `kern.nxbat_start` 为 0，ADSP 未启动 | 先核实 XO、内存带宽及 PDC6。验证周期采样后，充电状态和毫安级电流方向矛盾时保留原始诊断，不向系统上报，挂接后再次检查采样是否有效 |
| USB-C | 可检查 PM8550B 和 USB 设备计数，当前缺少 UCSI 查询入口 | 在已确认可用的周期电池会话中按需询问端口管理器，配合本地 CC、VBUS 查询 |

[USB 角色脚本](../scripts/nx729j-usb-role.sh)默认使用 `status`。在已核验主机指纹的 SSH 会话中可直接通过标准输入运行，例如在支持重定向的 shell 中使用 `ssh "$PHONE" /bin/sh -s status < scripts/nx729j-usb-role.sh`。实测旧内核返回 `kern.nxucsi unavailable`，另两条缓存分别显示 CC1 受电和 Alt Mode 离线。没有发起新的硬件操作。

### USB 数据角色查询

新代码参考 [Linux PMIC GLINK](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/ucsi/ucsi_glink.c)、[UCSI 连接器字段](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/typec/ucsi/ucsi.h)和[平板协议实现](https://github.com/UniXNU/QcomDwc3/blob/7c13943a757cd5e0234b51e13b159c858de6b57b/QcomUcsi.h)。只在受支持的内核、`--battery online` 配置、ADSP 和 PMIC 实测运行且完成一轮电池采样后，由管理员手动调用 `sudo sh scripts/nx729j-usb-role.sh sample`。该命令本身不能启动 ADSP。

1. 工具先检查缓存及接口。若本轮剩余时间不足，会等下一次电池采样结束，最长等待 12 秒。只向 `kern.nxucsi_query` 提交一次，不重试。
2. [协议实现](../package/NxUcsi.h)在原有 GLINK 通道上使用所有者 32779，先读邮箱。只处理空闲或已完成确认的 UCSI 1.1、1.2 邮箱。通过 WRITE_BUF 提交连接器 1 的 GET_CONNECTOR_STATUS 及该命令的完成确认，不发送角色交换、端口复位或电源控制命令。拒绝应答长度不符、连接器变化、超时和未归属的完成事件。协议失败后停用本次会话的后续查询。
3. [查询结果](../package/NxUcsiBridge.inc)有效期为 4 秒。脚本仅在取得新一代结果后触发一次 `kern.nxprobe=2`，对照前后的代数、状态字和本地端口信息。如果读取期间出现状态变化，丢弃本轮结论。对于已连接端口，还要核对 CC、VBUS、供电方向、USB 能力和数据角色。允许 PD 受电主机和供电设备。若初始读取或发送前收到通知，放弃旧读数。回显的 UCSI 状态字不能单独证明双方一致。主机控制器和外设能否枚举要另外验证。
4. 当 `st=-7 mismatch=sm` 时，`sm_e0_xor` 只显示电压状态位的变化。`sm_low_only=1` 表示仅低五位变化，仍拒绝该样本。`misc_bit7_raw` 仅保留原始位，无法单独据此判断进水或允许供电。

目前只在内存模拟的 QRTR、GLINK 和 sysctl 环境验证上述交互。未确认真机固件会在不复位端口管理器的情况下接受查询。尚未启用 xHCI、对外供电或 DP 输出。

### 硬件测试

[硬件脚本](../scripts/nx729j-hardware.sh)每次只发起一个动作。例子为 `sudo sh scripts/nx729j-hardware.sh panel`。系统不会在开机或枚举 sysctl 时自动调亮。

| 动作 | 行为 |
| --- | --- |
| `cached` | 只看最近的缓存，无需 sudo |
| `temp` | 一次性读取 TSENS，不启动调频或控温服务 |
| `panel` | 只读 DSI0、时钟和电源域状态，不发包 |
| `capture` | 屏幕亮起并确认门控就绪后，选页并连续两次读回亮度，禁止写入固定默认值 |
| `down` 或 `up` | 默认 32 个硬件码。新接口可在命令后指定 1–32 的整数，如 `down 4`。只作用一次，限基准上下 128 码，并回读确认 |
| `restore` | 回到本轮保存的亮度，核对读回值 |
| `port` | 单次读 PM8550B 的 CC 方向、插拔和 VBUS 检测，并附上可用的 UCSI 和 DP 状态 |

下版首测先读 `panel`。若 `gate=display`，先确认桌面已出图并亮屏。仅在亮屏、`gate=ready stopped=0` 时进行 `capture`。正常首读应有 `rc=0 rx=22/4`，且 `base` 等于 `verified`、`writes=0`。确认基准至少 96 后，先降一小步再恢复。新代码在命令触发时即统计写入尝试，即使随后超时也不会漏计。只有独立回读成功才更新 `verified`。若超时、出现黑屏、读回不一致或 `stopped=1`，停止操作并重启。异常后无法保证亮度或控制器已恢复。此功能通过 DCS 0x51 调节 OLED，尚未接入系统滑块。

USB 查询不启动 DWC3，不改端口角色或供电。没有 UCSI 消息时数据角色显示 `unknown`。DP 的 active/inactive 表示本地驱动状态。不要由此推断已经支持 Hub、外接显示或 PD 充电。

构建 52270139568 的实机记录为 `attached=yes cc=cc2 power=sink vbus=present data=unknown dp=inactive`。亮屏时多次采样均为 `gate=gcc gcc=80000003 packets=0 writes=0`。该内核在读 DISPCC 前返回，从未发出调光命令。

后续源代码按 SM8550 的 [gcc_disp_ahb_clk](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/clk/qcom/gcc-kalama.c#L1909-L1922) 和 [clk_branch_wait](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/clk/qcom/clk-branch.c#L99-L104) 单独识别 GCC 的使能位和硬件自动门控位。两位均开启时，空闲时钟可能报告停钟。保留电源域、DISPCC 各分支和 DSI 寄存器的独立检查，全 1 读数仍拒绝。此项只通过了主机模型测试，尚未编入上述内核。

### GPU 旋转实验

此镜像沿用 Adreno 渲染和 CPU 横屏复制。独立的 [GPU 验证代码](../package/nx729j-rotation/)使用固定版本的 AdrenoMetal 和 GopFramebuffer，在电脑上对比 AIR 计算与现有旋转结果。

```sh
python package/nx729j-rotation/check_rotation.py --adreno /path/to/AdrenoMetal --half-codes /path/to/GopFramebuffer
python package/nx729j-rotation/stage_presenter.py /path/to/AdrenoMetal /path/to/new-scratch-dir
```

使用 AdrenoMetal `a28c12ee`、GopFramebuffer `53f49cd5` 和 llvmlite。准备脚本只输出独立用户态源文件，保留原来的两个入口，并加入 BGRA 和 RGBA16F 旋转。正式接入前仍需验证 Metal 编译、内核和用户态协商、源帧同步、超时后回退及面板实测，单独设置 `fb-gpu=1` 无法完成这些步骤。

## 红魔图形启动

在 12 GB / 256 GB 的 NX729J 上，[横屏版](#横屏与直触对照)已进入 macOS 桌面。最初验证登录窗口的是第 2 项 **macOS - NX729J GPU log**。以下步骤只更新已有安装的启动包，保留系统卷、Data 和 UEFI。首次安装或其他卷布局不适用。

使用构建 51297977621 的原始 `boot.img` 和按[已有安装的内核更新](#已有安装的内核更新)准备的配套内核。实测内核来自[构建 51699676487](https://github.com/GZX0/nx729j-macos/actions/runs/51699676487)。在本地从自有 NX729J ROM 提取 **完整的** `vendor/firmware/a740_zap.mbn`。本次验证的文件为 12,088 字节，SHA-256 为 `3d6ed072b0887c0dae621f662564948932536e62c12d6feca2466c191b18b125`。不使用同目录的备份文件、拆分片段或平板固件。其他版本需另行核实。仓库不提供此文件或安装镜像。

在仓库根目录运行以下离线命令，`KERNEL_SHA256` 为内核构建日志中的原始摘要。输出文件需为新路径。

```sh
python3 scripts/nx729j-ufs-report.py ../boot.img ../ufs-nx-gpu.img \
  --watchdog ../nx729j.macho --kernel-sha256 "$KERNEL_SHA256" \
  --pe-nx-gpu ../a740_zap.mbn
python3 scripts/check-nx729j-boot.py ../ufs-nx-gpu.img
```

脚本检查内核、Data 卷标识和两份固件的固定摘要，要求原固件是 `__DATA_CONST` 内唯一匹配的页对齐对象。两份完整文件的 ELF 头和程序段一致。脚本替换整个等长对象，保持设备端固件认证流程和内核指令不变。参考[同型号 Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts)和[加载流程](../package/GpuPowerProbe.cpp)。

两个启动项都保留 `cam=0 nx-panel=1 ethernet=1 gpu-preempt=0 gpu-power=9 gpu-addon=1 gpu-metal=1 fb-gpu=0 dpu-scanout=0`。使用 CPU 复制到固件帧缓冲区。只有第 2 项开启预留区日志和独立统计。第 1 项尚未在本机验证。菜单手动选择，没有初始化 Data 或定时重启选项。测试前核对机型、槽和包的来源，仅使用配套的启动分区。系统本身会正常写入 Data。

## 手动启动与硬件验证

沿用上面的原始启动包、Data 和本机签名的 GPU 固件。为每个试验选一个新输出文件，将最后的 `--pe-nx-gpu` 换成下表中的一个选项。第 1 项均关闭无线和日志。保留原来已出图、已验证触控板和直接点按的镜像，以便回退到旧内核。

| 重打包参数 | 手动选择第 2 项 | 验证范围 |
| --- | --- | --- |
| `--pe-nx-touch ../a740_zap.mbn` | macOS - GT9916R log | 需要 [4ed8375](https://github.com/GZX0/nx729j-macos/commit/4ed83756f5a28185a0d7da0b3042dd6135bd4d1d) 或兼容内核。单指滑动控制相对指针，轻点在指针位置单击。保留 `wifi=0`。 |
| `--pe-nx-screen ../a740_zap.mbn` | macOS - direct touch log | 内屏直触，使用绝对坐标。第 1 项 macOS - touchpad 可切回相对指针。两项均保留 `wifi=0`。 |
| `--pe-nx-keys ../a740_zap.mbn` | macOS - touch and keys log | 直触和三个实体键，双音量键短按调出辅助功能快捷键。第 1 项 macOS - direct touch 关闭实体键和快捷键。 |
| `--pe-nx-fence ../a740_zap.mbn` | macOS - GPU wait log | 两项都开直触和侧键。第 1 项 macOS - touch and keys 使用原显示路径。第 2 项在 CPU 读画面前检查 GPU 完成进度，记录 `NXFENCE`。 |
| `--pe-nx-landscape ../a740_zap.mbn` | macOS - large landscape | 使用[构建 51841623436](https://github.com/GZX0/nx729j-macos/actions/runs/51841623436) 或兼容内核。第 1 项保留竖屏，第 3 项按面板原生分辨率横屏。三项都保留直触、侧键和 GPU 等待。 |
| `--pe-nx-landscape ../a740_zap.mbn --nx-fullscreen` | macOS - large landscape | 用同一横屏内核，仅从 Apple 设备树移除屏幕开孔属性。三种模式共用该设备树。 |
| `--pe-nx-hardware ../a740_zap.mbn` | macOS - large + HW check | 包含上述屏幕修改。仅第 2 项增加 ADSP 和 WCN 只读采样。第 1、3 项保留原横屏版的参数。 |
| `--pe-nx-preflight ../a740_zap.mbn` | macOS - driver checks | [固件与账户联合检查](#固件与账户联合检查)。第 2 项放大横屏，只读检查固件布局和供电档位。三个启动项共用通用屏幕外形和手动诊断脚本。 |
| `--pe-nx-rails ../a740_zap.mbn` | macOS - Wi-Fi rail check | 第 2 项在联合检查上增加命令数据库和 TCS0 采样。保留 `rm8`。 |
| `--pe-nx-kiwi ../a740_zap.mbn` | macOS - NX729J Kiwi | 第 2 项从本机 modem_a 读取红魔 AMSS 候选文件，关闭 ADSP 和射频。随包附带手动运行的 `net`，见[无线与 SSH](#wcn7850-与远程调试)。 |
| `--pe-nx-spmi ../a740_zap.mbn` | macOS - NX729J SPMI | 保留 Kiwi 版固件检查和 `net`。只在第 2 项通过 SPMI 观察通道读取供电和 GPIO3，未请求上电。 |
| `--pe-nx-wcn ../a740_zap.mbn` | macOS - WCN state log | 将 `wifi=0` 改为 `wifi=1`，用 `log-wifi=1` 替换 GPU 统计。保持 `touch=0`，不连接无线网络。新旧内核的探测范围不同，见下文。 |

### 内置触摸

[构建 51762660904](https://github.com/GZX0/nx729j-macos/actions/runs/51762660904) 对应 [3551990](https://github.com/GZX0/nx729j-macos/commit/3551990cf95bdfeba8e71259f4eb3ad0d9796f60)。保留原有安装，只更新 boot_a。机主确认第 2 项可进入登录画面，手指滑动能移动光标，轻点可以单击。没有为了提取日志再次重启。此结论只覆盖这台设备的单指输入。

按照[同机型设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L776)和移植包设备树，GT9916R 在 QUP1 SE4、SPI CS0 上工作，模式 0、上限 1 MHz。SPI 信号用 GPIO44 至 47，低有效中断为 GPIO25，低有效复位为 GPIO24，GPIO59 使能 IOVDD，L14B 为 3.2 V。坐标范围为 17856 × 39680，对应 1116 × 2480 面板。参考 [Linux Goodix Berlin](https://github.com/torvalds/linux/blob/v6.18/drivers/input/touchscreen/goodix_berlin_core.c) 和[同机型 Windows 驱动](https://github.com/NikkaGames/GT9916R_Windows_NX729J)。

`nx-touch=1` 挂接[相对鼠标](../package/NxTouchMouse.cpp)，多指或坏帧会取消单击。`nx-touch=2` 只挂接[内屏触摸设备](../package/NxTouchScreen.inc)。两者在挂接成功后才启动 [Goodix 线程](../package/NxTouch.inc)，跳过平板 Novatek 下载流程。读取版本、产品 ID、IC_INFO 并检查长度、布局和校验和。事件地址只接受 `0x10308`。本机的滑动和单击都经过了该检查，其他面板或固件版本仍需验证。只向通过检查的事件邮箱发送单字节状态清除，不更新触控固件。

直触参考[一加平板的事件服务绑定](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/c5dee36fa8637bc6b558168fc0609f5ae8750547/drivers/board/erhai/touch/Nt36536.cpp#L534)和 [UniXNU 的内屏标识](https://github.com/UniXNU/ShengHidInput/blob/57ad33add7ec79c129c0c657307e009c2f09ff3a/NativeHidInput.cpp#L481)。[触点报告](../package/NxScreenReport.h)使用 HID Digitizer / Touch Screen，按竖屏将两轴分别映射为 0 至 32767。十个固定槽位保留各自的触点编号。异常时取消并释放触点，等待手指全部离开。驱动只给自己的事件服务设置与内屏相同的 `displayUUID`。诊断计数不含坐标或屏幕标识。

[构建 51783075845](https://github.com/GZX0/nx729j-macos/actions/runs/51783075845) 的第 2 项已在这台手机上验证。机主确认登录画面能在手指落点直接点按，点密码框没有自动弹出键盘。PE 两次读取一致。第 10 秒的采样已进入阶段 11，最后一份采样在第 50 秒，383 帧、0 个坏帧、301 次成功上报，GPU 挂起和重启均为 0。尚未验证多指手势和桌面登录。选择重设密码后记录到 launchd 的关机流程，记录结束前未见内核崩溃。没有证据证明已进入恢复环境或已更改密码。

### 侧键和辅助功能

仅在 `nx-touch=2 buttons=2` 时启动[侧键轮询](../package/NxButtonPoll.inc)。参考[红魔主线 Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L84)和[现有驱动](../package/ButtonProbe.cpp)。PMK8550 PON 的 RT_STS 位 7 和 6 分别是电源键和音量减，PM8550 GPIO6 的位 0 低有效表示音量加。通过 SPMI 观察窗口读取，不配置 PMIC 中断、PDC 或平台休眠。连续八次读取失败停止轮询，直触保持独立。

登录画面出现后先松开所有按键，再同时按住音量加减约 0.2 秒，随后一起松开。[按键过滤器](../package/NxKeyFilter.h)要求两个按键相隔不超过 120 毫秒，重叠至少 40 毫秒，700 毫秒内完全松开。夹按电源键、读取错误或长按都会取消快捷键。[独立 HID 设备](../package/NxSideKeys.inc)只发送一次 Option + Command + F5 及其释放，不输入密码。面板打开后用手指选择[辅助功能键盘](https://support.apple.com/zh-cn/guide/mac-help/mchlc74c1c9f/mac)。登录窗口允许的选项受系统配置影响。

合并版锁屏时，内核成功上报双音量键，但用户没有看到辅助功能面板。为当前控制台用户开启辅助功能键盘并启动系统自带的 Assistive Control 后，正常重启，机主确认键盘随自动登录出现，桌面双音量键可弹出面板。锁屏仍需独立验证。远程窗口计数在已出键盘时也曾返回零，不能据此判断窗口是否可见。

可从已登录用户的会话执行 `osascript -l JavaScript scripts/nx729j-keyboard.js status` 查看开关和进程。改用 `show` 可按需开启键盘并请求启动系统现有的用户服务。使用本机系统版本的 UniversalAccess 私有接口，其他版本需复核。此命令不模拟按键、不会写入密码，也不修改登录窗口或锁屏策略。

单按侧键走 Consumer Control，电源键不延长按压时间。试验保留 `audio=0 adsp=0 platform-sleep=0`。不要同时按住双音量键插拔 USB 或开机。

[构建 51788094584](https://github.com/GZX0/nx729j-macos/actions/runs/51788094584) 已验证音量键响应和双音量键调出辅助功能面板。面板与壁纸快速交替，未验证键盘选择、密码输入、实际音量变化或休眠唤醒。遇到强烈闪烁请停止观看。

后续内核新增 `sysctl -n kern.nxinput`，只读触控帧、侧键轮询、HID 报告尝试、面板开关状态和复制计数。可在同一桌面操作前后各读一次。多帧可能来自一次触摸，轮询次数也不代表按键次数。输出不含坐标、键值、屏幕内容或地址。R5 不含此接口。

### 登录画面闪烁

[构建 51807530021](https://github.com/GZX0/nx729j-macos/actions/runs/51807530021) 已在 NX729J 上验证。使用 `--pe-nx-fence` 打包，更新 `boot_a`，选择第 2 项 `macOS - GPU wait log`。机主确认登录窗口和辅助功能面板不再闪烁，屏幕键盘可向密码框输入字符。保留直触和双音量键快捷键。尚未确认登录进入桌面，也没有这轮的等待计数。

上一版闪烁时的日志经 Linux PE 两次读取，结果一致。保留的两条辅助功能快捷键成功记录相隔约 176 秒，无法解释几秒内多次交替。WindowServer 在关机阶段正常退出。最后一份统计有 2546 次有效提交、2546 次 CPU 复制和 2546 次回收，没有空白帧请求、硬件翻页或 GPU 挂起记录。复制完成计数不能说明复制时源画面已经画完。

[固定版本的显示驱动](https://github.com/UniXNU/GopFramebuffer/blob/53f49cd506aa8e07adcfda22a620a2c70671e5b6/NativeLegacyDisplay.cpp#L1918)在直接扫描输出时等待 GPU。红魔当前使用 `fb-gpu=0 dpu-scanout=0`，由 CPU 把单层图像复制到固件帧缓冲。[实验补丁](../patches/nx729j-display.patch)保留 AppleDisplay 回退和原缓存刷新。上述实测版本在内屏 `nx-panel=2` 启用复制前等待，横屏版将其扩展到模式 3 和 4。它按交换请求及验证时间固定第一次查询到的全局提交序号，后来的提交不延长目标。GPU 尚未发布且没有捕获目标时，早期画面直接复制。遇到锁忙或未完成，工作循环定时器每 200 微秒重查，达到 50 毫秒或定时失败后退回原复制路径。不开 DPU 直扫或硬件背光。

先确认 `NXFENCE start enabled=1`。统计中 `frames` 为检查次数，`waits` 为进入等待的请求数，`fallback` 统计超时或定时失败，`max_us` 为最长等待时间。若出现 `NXFENCE slot470 during wait`，需分开核对[上游 macOS 时序查询与队列清理的修复](https://github.com/UniXNU/GopFramebuffer/commit/c24022f03d812b2d7637825fe3e91896d6bba100)。此试验保留原队列接口。等待 GPU 只能改善复制前的源画面一致性，无法保证复制过程与面板刷新同步。

### 横屏与直触对照

[构建 51841623436](https://github.com/GZX0/nx729j-macos/actions/runs/51841623436) 使用 Xcode 26.3 和现有安装的卷标识。本机重打包后为 71,278,592 字节。独立解包后逐簇比对内核，并与已出图的 51699676487 版本核对 UEFI、DTB、图形组件、Data 种子和其余 FAT 内容。三项内核参数长度依次为 962、996 和 996 字节。机主已在横屏下登录原账户，照片显示 Finder、Dock 和系统设置，未确认选的是第 2 项还是第 3 项。首次进入桌面看到 WindowServer 意外退出提示，尚未核实对应崩溃时间。

[e207848](https://github.com/GZX0/nx729j-macos/commit/e207848e63aa0ae2b6a35efe789efd378915d244) 新增三种手动启动模式。[5b754e8](https://github.com/GZX0/nx729j-macos/commit/5b754e85ada0f199c8a02bf0344f736bab54d07e) 修复了 Apple Clang 在计算单指 HID 描述符长度时的编译错误。用 `--pe-nx-landscape` 单独打包。[脚本](../scripts/nx729j-ufs-report.py)检查内核中的横屏标记、FAT32 目录项和两份簇链，只在原菜单已占用的两个簇内扩展配置文件。三项均保留已有 Data，使用 `nx-touch=2 buttons=2 wifi=0 adsp=0`，没有初始化选项。

| 菜单项 | `nx-panel` | macOS 逻辑尺寸 | 预留区日志 |
| --- | ---: | --- | --- |
| 1. macOS - portrait | 2 | 1116 × 2480，竖屏对照 | 关闭 |
| 2. macOS - large landscape | 3 | 1760 × 792，等比例放大，界面元素较大 | 开启 |
| 3. macOS - native landscape | 4 | 2480 × 1116，原生像素横屏 | 开启 |

先试第 2 项，横握时让 **USB 接口朝右**。UniXNU 菜单和早期控制台仍按竖屏显示。进入图形界面后，检查登录窗口、辅助功能面板和屏幕键盘的显示及点按位置，再用第 3 项比较文字大小和操作流畅度。若方向或触点不对，重启后选第 1 项对照。保留已验证的竖屏镜像用于回退。

第 3 项在满屏、同尺寸提交时一对一旋转像素。第 2 项使用最近邻将画面按 31/22 放大，细字可能有锯齿。macOS 还能自行选择界面缩放。两项的[联合测试](../tests/nx729j_landscape_host.cpp)把桌面坐标编码为像素，再把每个面板像素中心模拟为 GT9916R 输入。用 32768 档归一化坐标映射回桌面，原生档应逐像素相符，放大档各轴最多差一个逻辑像素。此测试不含 WindowServer 和真实触摸噪声。

[显示驱动](../package/LegacyDisplayProbe.cpp)和[内屏触摸设备](../package/NxTouchScreen.inc)共用方向判断。内屏须为未旋转的 1116 × 2480、32 位固件帧缓冲，且关闭 GPU 复制和 DPU 直扫。[CPU 复制](../package/NxLandscape.h)负责旋转和缩放，保持面板时序与物理映射不变。[触点报告](../package/NxScreenReport.h)同步交换 HID 物理宽高，按归一化坐标 `(y, 32767 - x)` 上报。抬手和取消复用最后的位置。检查日志时，`NXLAND mode=1` 表示选择了横屏路径，具体尺寸看 `desktop`，面板仍应为 `panel=1116x2480`。`valid=1` 和 `NXTOUCH screen event bound=1` 分别表示尺寸检查和事件服务绑定成功，触点精度仍需实测。

### 全面屏和桌面检查

红魔 8 Pro 使用屏下摄像头。旧版 `kernel.macho.adt` 的 `/product/partially-occluded-display` 继承了笔记本配置，值为 1。相机启动参数 `cam=0` 与屏幕遮挡属性独立。参考 [Vermeer 的改动](https://github.com/yalei16/UniXNU-vermeer/commit/9ce4802881ba79e05f4123e4a88ca06e40cae0e1)，新构建从板级配置中删除该属性。复用旧启动包时，[重打包脚本](../scripts/nx729j_cutout.py)核对目录、双份 FAT、原始摘要和所有节点，仅从 product 删除这一项。属性数从 38 变为 37，文件从 19,024 缩至 18,984 字节，簇链不变，保留 OLED、圆角和机型。另有 [OPPO 平板记录](https://github.com/ly666hhh/Mac27-for-OPPOpad5pro/blob/68fded2cd204e7ae1731ea6cb89cc43ab0a7fd1c/patches/kernel/0015-a840-notchless-product.patch#L4-L10)显示将属性置零后仍有遮蔽。需实机核实菜单栏中部是否恢复显示，并复测触控。

[构建 51857416066](https://github.com/GZX0/nx729j-macos/actions/runs/51857416066) 对应 [35a5d98](https://github.com/GZX0/nx729j-macos/commit/35a5d980c0974107b03adcd55e1d02d9785c1b46)，使用 Xcode 26.3。配套内核的两个 sysctl 符号各有一份。本地打包后为 71,270,400 字节，三项参数分别为 962、995、996 字节。独立解包时将删除的属性插回原位置并复原属性数和文件长度，设备树摘要与原版一致。UEFI、DTB、附加包和 Data 种子也通过了比对。以上为离线检查。

检查版内核提供只读的 `kern.rm8`。XNU 已有 `kern.nx`，使用不同名称避免重复注册。用 `--pe-nx-hardware` 打包后，手动选择第 2 项 **macOS - large + HW check**。这项在原放大横屏参数上只替换四项，使用 `wifi=1 adsp=1 log-wifi=1 log-audio=1`，保留 `log-sys=1 audio=0 cam=0`，不启动蓝牙控制器、DSP 或音频服务。无线和 ADSP 采样只读取启动时遗留的状态。系统仍正常写 Data，预留区仍会记录本次启动日志。

进入桌面后在终端执行 `sysctl kern.rm8`，无需管理员权限。只保留五行数字报告，避开其他终端内容。可在开发机上用 `python3 scripts/nx729j-status.py status.txt` 离线解码。

- `writes`、`errors` 和 `read_errors` 分别是本次启动的 Data 写入、持久化错误和 UFS 块失败计数。看不到块错误也不能证明账户服务工作正常。
- `adsp st=2` 表示完成调查。负数表示失败，核对 `err`。共享内存中的项目存在不代表电池服务已就绪。未知电量不能当作零电量。
- `wcn st=2` 才有有效的时钟和引脚快照。后三组数字依次为 GPIO76–79、80–83、94–96 的复用配置和输入输出位。若处于外设复用模式，不能单靠 GPIO 位推断供电状态。此版不提供无线连接或电量图标。

### 51857416066 桌面实测与屏幕外形

手机已从检查版进入横屏桌面，终端成功读到五行状态。Data 持久化错误和 UFS 块失败均为零。调查时可见 SMEM 的 ADSP 和全局分区，以及 478 和 479 两项，未确认 DSP 已运行或电池服务已上线。PCIe0 电源域没有报告开启，蓝牙串口和无线使能引脚处于 GPIO 输入模式。这些结果描述启动阶段，不能判断用户态密码修改是否能成功。

删除 `partially-occluded-display` 后，顶部黑色胶囊仍在。[OPPO Pad Mini 同版本记录](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release/pull/18)指出 `artwork-device-subtype = 1986` 会选择含中央开孔的屏幕外形。另有[同版本记录](https://github.com/mccding/Snapdragon8Elite-Hackintosh/blob/827cd283edeaf92b8abaf6c119761be1c7f2945f/docs/kb/v0.7.0-20261222/issues/display/DISPLAY-002-26c5035r-on-demand-dynamic-island-pin-workflow.md)涉及独立绘制的菜单栏浮层。两种效果需分别验证。

在原始打包命令中使用 `--pe-nx-hardware ../a740_zap.mbn --nx-plain-artwork`。使用构建 51857416066 的同一内核，沿用该版四项菜单。新加的开关仅将 Apple 设备树 product 节点的 `artwork-device-subtype` 从 1986 改为 0，保留 OLED、圆角、原机型及触屏映射。把该值还原后，新旧 FAT 逐字节相同。测试第 2 项时观察菜单栏中央与左右两角，并验证菜单点击和触控落点。该变体不更新账户服务。

### 账户与 Data

**R5 实测更新。** 机主授权在已登录的原账户上手动应用兼容策略。此前该账户没有 Secure Token，也没有停用后续申请的标记。应用后读回标记，系统 `passwd` 返回成功，使用新密码在不同连接中通过 SSH 登录。用系统工具同步已有自动登录配置，核实目标仍为当前账户、凭据文件已更新且权限为 0600、`autoLoginUserScreenLocked` 为 0。未重启，开机效果与钥匙串仍待验证。其他账户未更改，未验证系统设置中的图形改密。

[单账户工具](../scripts/nx729j-account.sh)参考 [UniXNU 已有账户迁移](https://github.com/UniXNU/UniXNU/commit/68ce043acc774480778e968da1fb05d04cf8dd6b)。不随开机执行，不创建用户，不设置密码。只适用于未管理、FileVault 已关闭、系统报告 Secure Token 为 DISABLED 的本机控制台账户。脚本验证登录身份、账户记录、存储健康状态及令牌状态。遇到未知格式或不一致时拒绝操作。该策略阻止此账户后续申请 Secure Token，可能影响将来启用 FileVault。请保留旧密码，钥匙串可能仍需它。

以账户本人身份在手机的终端运行 `sh ~/rm8pw check`，其中 `~/rm8pw` 是手动复制到个人目录的脚本（LF 换行，权限 0600）。`eligible` 表示满足先决条件。只有本人明确同意变更后才运行 `sh ~/rm8pw apply`，按系统提示确认。返回 `verified` 或 `present` 时无需重复应用。独立的 `passwd` 命令负责实际改密。使用核验过主机指纹的交互式 SSH 会话时，两个脚本参数分别为 `ssh-check` 与 `ssh-apply`，仍要求与本机控制台为同一账户。不要在命令行或日志中写密码。

在 R5 原账户上打开“用户与群组”后，设置扩展在第 4 秒和第 9 秒均仍在运行。可在当前用户右侧点 ⓘ，选“更改密码”。未在该界面提交第二次密码修改。若再次改密，新的登录凭据也会影响 SSH。应另开会话验证，检查自动登录和钥匙串能否使用。

#### R5 锁屏面板测试

开机自动登录、熄屏后要求密码和修改账户密码需要分开验证。R5 上 `sysadminctl -screenLock status` 仍显示立即要求密码。保存关闭选项返回 `MKBDeviceSetGracePeriod error -1`。在图形会话中能通知 SessionAgent，但 AppleKeyStore 连接失败。复现系统设置空白页时，`LockScreen.appex` 在请求 `aks_get_configuration` 失败后退出，早前同扩展的故障记录为 SIGTRAP。

R5 第 2 项的实际参数含 `aks=1`，缺少 [KeyStoreProbe.cpp](../package/KeyStoreProbe.cpp) 注册服务所需的 `offline-key-events=1`。真机 `kern.unixnu_aks_diag` 报 `enabled=1 stage=0 opens=0 calls=0`。当前 [AppleKeyStoreState](https://github.com/UniXNU/AppleKeyStoreState/blob/f08daaacce161c5eb462c5fc29fc3aded248e1a9/NativeKeyStoreEvents.cpp) 含读取配置的 selector 31，默认宽限期为零。该上游版本没有配置写入接口 30。后续实测见[锁屏设置读写](#锁屏设置读写)。

使用原始私有 R5 镜像运行以下命令。省略输出路径时仅在内存验证。工具拒绝覆盖已有文件。

```sh
python scripts/nx729j-aks-menu.py wifi-wcn7850.img wifi-wcn7850-keyStore-ssh.img
```

此镜像仅在原菜单关机项前插入第 5 项 `macOS - KeyStore SSH`，保留前四项和默认关机，沿用 R5 内核、固件及 Data 种子。第 5 项基于第 2 项，在 `dpu-scanout=0` 时省略两个闲置参数，加入服务注册开关。菜单占 5782 字节，该项参数 987 字节。它与电池测试菜单分别打包，不能按另一镜像的编号操作。

此五项菜单未刷入手机，后续改用两项菜单完成了服务注册测试。若使用这份旧菜单，先确认桌面与 SSH，再用 `sysctl -n kern.unixnu_aks_diag | head -2` 查看注册阶段与调用计数。预期 `stage=3`，打开锁屏页后复核 selector 31。单独测试设置能否保存、回读、实际唤醒及重启持久性。不要仅凭开机自动登录或页面恢复就认定已关闭唤醒密码。如登录异常，回到原第 2 项，避免操作重设密码或重建 Data。切回旧项不会回滚账户、钥匙串或其他持久数据。

#### R5 开机启用 SSH

原 R5 在本次手动开启远程登录后可从 SSH 登录，TCP 22 同时监听 IPv4 和 IPv6。`launchctl print-disabled system` 显示 SSH 已启用，磁盘覆盖值为 `false`，系统自带 `ssh.plist` 的 Disabled 默认值为 `true`。[启动策略](../package/BootWatchdogPolicy.c)在 Data 挂载后、launchd 启动前重写 `disabled.plist`。原菜单没有保留 SSH 的启用值，因此本次连接正常也无法保证重启后继续监听。

需要每次启动都启用远程登录时，可以在打包时显式选择 `--ssh-on-boot`。下列命令从未改动的 R5 镜像生成一个独立的测试镜像，无需编译内核。

```sh
python scripts/nx729j-aks-menu.py wifi-wcn7850.img wifi-wcn7850-keystore-autossh.img --ssh-on-boot
```

| 选项 | SSH 自启策略 | AppleKeyStore 注册开关 |
| --- | --- | --- |
| 第 2 项 `macOS - WCN7850 R5 SSH` | 启用 | 保持原 R5 行为 |
| 第 5 项 `macOS - KeyStore SSH` | 启用 | 增加 `offline-key-events=1` |
| 第 1、3、4 项及关机 | 原样保留 | 原样保留 |

第 2 和第 5 项使用 `enable-jobs=com.openssh.sshd`。保留 `fb-gpu=0`、触控、无线日志和看门狗。禁用直接扫描输出后，省略两个闲置的 DPU 参数。[锁定的 GopFramebuffer](https://github.com/UniXNU/GopFramebuffer/blob/53f49cd506aa8e07adcfda22a620a2c70671e5b6/NativeLegacyDisplay.cpp#L409)在省略 `fb-half=0` 时仍选择线性模式。镜像打包前检查内核没有读取 `fb-bgra` 的标记。新菜单为 5780 字节，第 2 和第 5 项参数分别为 975、996 字节。两次模拟启动的策略文件均只含一项 `com.openssh.sshd=false`，即禁用标志为假。尚待真机重启验证。

后续用 `nx729j-wifi-image.py` 构建 R5 时也可添加此选项。它只对第 2 项和可选的联网电池项生效，不改变备用固件和离线测试项。未加该选项时延续原行为。使用自启项时，在共享设置中关闭远程登录只对本次运行有效，下次选择该项会再次开启。仅在可信网络测试，避免使用弱口令。此选项不会新增用户、写入 SSH 密钥或配置热点。

实机验证时等 Wi-Fi 重连并获取地址，再由电脑用已核对的主机指纹打开新的 SSH 连接。可在连接中用 `launchctl print-disabled system | grep com.openssh.sshd` 查看启用状态。macOS 可以按连接请求启动服务，不要求一直有空闲的 sshd 进程。

#### 早期故障记录

现有账户能登录，终端在确认新密码后报 `passwd: general failure`，新建用户也无法正常登录。两个账户的 Secure Token 状态均报 DISABLED。此结果仅反映查询时的状态，不能确定改密时的令牌申请结果。[Apple 的 passwd](https://github.com/apple-oss-distributions/system_cmds/blob/408bba7453608006b89772db185defbac8fe2fd0/passwd/pam_passwd.c#L44-L73)调用 PAM，[OpenDirectory 模块](https://github.com/apple-oss-distributions/pam_modules/blob/a8705983365bdb9b5c6c1ff5fd55c321dc01deec/modules/pam_opendirectory/pam_opendirectory.m#L382-L411)可能返回 PAM_ABORT，对应 [general failure](https://github.com/apple-oss-distributions/OpenPAM/blob/4109ed3e83de0ff27e0e5b8a2be9cf911ffda483/openpam/lib/pam_strerror.c#L154-L155)。该描述不足以判断具体原因。[UniXNU 账户问题记录](https://github.com/UniXNU/UniXNU/pull/429)包含相同症状。保留现有账户和钥匙串。这里的内核更新不改认证配置、不重置密码，也不重新生成 Data。

### 固件与账户联合检查

[51902027822](https://github.com/GZX0/nx729j-macos/actions/runs/51902027822) 加入 `adsp=3`。[51915412836](https://github.com/GZX0/nx729j-macos/actions/runs/51915412836) 还检查 UFS 分区界限、分配失败，并编入电池服务等待逻辑。后者已从 `boot_a` 进入横屏桌面，机主确认顶部胶囊消失。保留 OLED、圆角和触摸映射，当前 [board.toml](../board.toml) 的 macOS 27.3 配置同时移除开孔属性并将屏幕外形子类型设为 0。

这轮 Data 写入错误和 UFS 读取失败计数均为 0。固件布局检查通过，DTB 与 DSP 跨度为 12 和 66,048 KiB，LCX/LMX 档位索引为 7 和 4。TCS1 采样时空闲，未见命令或待处理中断。没有启动 DSP 或查询电池。无线相关九个时钟的关闭位均置位，WLAN_EN 为输入。旧版只读取 GDSCR 第 31 位，无法确认电源域切换结果。

机主确认本轮仅登录和运行诊断。十分钟窗口中出现一次创建 AKS 验证器失败，不能归因于改密，也不能确定返回码。上游后来为[已有安装](https://github.com/UniXNU/UniXNU/commit/68ce043acc774480778e968da1fb05d04cf8dd6b)增加本地用户令牌策略迁移。这会改变账户行为。当前启动包没有导入这项迁移，也不改自动登录设置。

按[图形启动](#红魔图形启动)的命令将最后一项改为 `--pe-nx-preflight ../a740_zap.mbn`。打包器要求内核含 NX729J 专用的预检函数、导出符号和报告格式。不要手动将其他内核改成 `adsp=3`，旧平板代码可能直接启动 DSP。

两个构建的第 2 项均使用 `wifi=1 adsp=3 audio=0 cam=0`。第 1、3 项仍为 `wifi=0 adsp=0`。核对三个菜单的参数分别为 962、995、996 字节。两份本地镜像均通过逐簇内核对照。独立解包后还原菜单、Apple 设备树和附加文件，UEFI、DTB、Data 种子和其余 FAT 内容与已出图版相符。

进入桌面后可手动运行以下命令，无需管理员权限。只查看硬件时用 `sysctl kern.rm8` 即可。

```sh
sh /var/ngpu/rm8
```

[脚本](../scripts/nx729j-rm8.sh)作为第 374 个文件加入 NGPUADD2。打包器核对原文件、脚本和双份 FAT，仅使用原始末簇的 1,968 字节空闲空间。51915412836 版占 1,064 字节，后续支持两分钟窗口的版本占 1,368 字节。正常开机会通过现有附加包安装流程在 Data 放置 `/private/var/ngpu/rm8`，权限 0444。脚本不会随开机执行，不提示输入密码，不改账户，不写诊断文件，不访问网络。旧启动包不会主动删除这个文件。

仅把 `sysctl kern.rm8` 的五至九行数字交给 `scripts/nx729j-status.py`。账户脚本另行统计最近十分钟事件，新版可用 `sh /var/ngpu/rm8 2` 限制到两分钟，先统计再查令牌。系统可能过滤消息，窗口也可能包含其他操作。计数为零只说明没看到对应文字。无需反复改密或上传原始日志。

| 字段 | 解读 |
| --- | --- |
| `fw st` | 0 未采样，1 进行中，2 布局与档位检查通过。−1 至 −5 依次是 DTB、DSP、命令数据库拷贝、LCX、LMX 首个失败项，`err` 为错误值。继承状态调查独立看 `adsp st`。 |
| `dtb_kib dsp_kib lcx lmx` | 加载范围和最大供电档位索引。−1 未取得。A17 样本实际跨度 12 和 66,048 KiB。只检查分片首尾、头部、边界和重叠，不执行 PAS 认证、加载或供电。 |
| `token` | 当前账户 Secure Token 状态。[Apple 说明](https://support.apple.com/guide/deployment/dep24dbdcf9e/web)涉及卷密钥，不能据此判定账户被停用或密码错误。 |
| `policy_allow policy_reject generic_fail` | 分别命中允许改密、策略拒绝、OpenDirectory 通用失败。最后一项旧名称为 `od_fail`。 |
| `change change_fail verify verify_fail` | 分开统计密码修改与密码验证相关的日志行，无法直接换算成操作次数。 |
| `unsupported not_ready permission unknown` | 只按验证器创建失败同行末尾的明确返回码分类。缺少明确码的记录归到未知。 |
| `first_sep sep_fail verifier_fail unsupported` | [同版本 OPPO 报告](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release/issues/97)显示策略通过后仍可能创建凭据失败。只有同一行同时出现创建 AKS 验证器失败和 `0xe00002c7` 才计入 `unsupported`。 |
| `unlock_fail unlock_eilseq` | 与 APFSVolumeSetUnlockRecord 同行的失败或 EILSEQ 特征。参考[一加案例](https://github.com/yzddmr6/onepluspad-2pro-macos/issues/272)。本机尚未证实。 |
| `logs=unavailable` | 系统日志工具未成功完成，丢弃部分结果。不据此判断凭据状态。 |

### 下一步的硬件依赖

| 功能 | 红魔硬件与现有代码 | 验证顺序 |
| --- | --- | --- |
| 电量与充电状态 | [设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L987)指定 NX729J 的 ADSP 固件。[电池服务](../package/BatteryProbe.cpp)依赖 DSP 的 PMIC GLINK。 | 先核对预留区和本机固件。[ADSP 探测](../package/AdspProbe.cpp)的 1 档只检查继承状态，2 档才会加载固件并启动通信。 |
| 音频 | 红魔使用 [WCD9385 与 TFA98xx](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L755)。[现有平板音频路径](../package/AudioProbe.cpp)针对六个 CS35L43 功放。 | 先验证 ADSP 和音频服务，再核对耳机、麦克风和功放路由。保留功放关闭。 |
| 屏幕亮度 | [红魔面板](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L1098)是 RM692H0 OLED。[平板亮度驱动](../package/AppleARMBacklight.cpp)写两颗 KTZ8866 的 I²C 寄存器。 | 移植包还包含 MAGIC 面板，先核对当前面板、DSI 时序和亮度控制指令。保留 `backlight=0`。 |

对第三方 HyperOS 移植包 A17 的 `modem.img` 和设备树做了离线比对。设备树的 `adspslpi_region` 从 `0x9ea00000` 开始，长度 `0x4080000`。包内 `adsp.mdt` 有 52 个程序头，按加载段计算的跨度正好是 64.5 MiB，结束地址为 `0xa2a80000`（不含）。平板代码的 `kAdspSize` 为 `0x4680000`，映射范围多 6 MiB。此差异本身不能证明发生过越界写入。

[585c5f5](https://github.com/GZX0/nx729j-macos/commit/585c5f5c860f5a12cb169062c2953f51c69c8ec9) 对已有 SMEM 项目重新检查实际长度。SMP2P 的 429、443 项均须 4 字节对齐，且能容纳所有条目。[GLINK 的 478 描述符](https://github.com/gregkh/linux/blob/v6.18.66/drivers/rpmsg/qcom_glink_smem.c#L266-L301)须恰好 32 字节且按 4 字节对齐。479 是 AP 申请的发送队列，480 是 DSP 提供的接收队列，两者长度独立。已用 16 组[合成用例](../tests/nx729j_adsp_survey.cpp)检查复用和拒绝路径，仍需真机验证。不要从队列存在推断电池服务已启动。

后续源码在 `adsp=1` 的只读调查里核对 RSC v3 的 TCS1。新版状态行增加 `tcs`，-1 表示无可用快照，低三位依次为控制器空闲、命令使能和中断待处理。即便值为 1 也只能说明采样瞬间的状态，不能确认通道所有权、时钟和互连带宽。解析工具同时兼容构建 51857416066 的旧五行输出。

独立测试项的 ADSP 启动路径要求邮箱实际接受发送，同时检查 IPCC 和 RSC 中断挂接结果。投票需同时收到本次中断、控制器空闲和两条命令完成。超时则停止，不清空或复用在途请求。参考 [Linux rpmh-rsc](https://github.com/gregkh/linux/blob/v6.18.66/drivers/soc/qcom/rpmh-rsc.c)，用[模拟寄存器测试](../tests/nx729j_adsp_power.cpp)验证成功、失败及迟到的中断。以上变化不在 51857416066 的两个屏幕对照包中。

从 e207848 起，[macOS 构建脚本](../scripts/build-gop-legacy-display-27.py)为 ADSP 启用 `NX729J_ADSP=1`。若后续启动 DSP，[加载器](../package/AdspProbe.cpp)仅接受本机同一 `modem:` 分区中的 `adsp_dtb` 和 `adsp`，拒绝其他固件目录。[边界检查](../package/NxAdspLayout.h)将 DTB 限于 `[0x9e980000, 0x9ea00000)`，DSP 限于 `[0x9ea00000, 0xa2a80000)`。两份镜像都要在 PAS 认证前通过逐段检查，可重定位镜像还要检查按页取整后的跨度。横屏菜单保持 `adsp=0`，未验证 DSP 启动、电池上报或音频。

### 电量与 USB 在线状态的只读探测

周期读数协议只在主机模拟环境验证。每轮依次读取电量、USB 在线、充电状态、电压、电流、温度，全部收到才发布结果。10 秒开启下一轮。断线、超时或数据过期立即撤回。现有 R5 启动菜单没有开启此模式。主动 ADSP 路径还增加了复位前检查，拒绝将加载过程中提前到达的 READY 或 HANDOVER 当成本轮成功。

[2c7d6f2](https://github.com/GZX0/nx729j-macos/commit/2c7d6f2dc70542cf9486b390087b6273fac0dceb) 将一次性采样接到 [charger_pd 就绪检查](../package/NxBatterySession.h)。以下逻辑仅供后续主动测试内核使用。当前菜单不包含 `adsp=2 battery=1`，不会启动这条路径。

参考 [Linux PMIC GLINK](https://github.com/torvalds/linux/blob/v6.18/drivers/soc/qcom/pmic_glink.c) 和[一加 QRTR](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/c5dee36fa8637bc6b558168fc0609f5ae8750547/drivers/soc/power/Sm8750Power/Sm8750Qrtr.c)。红魔 A17 固件中 `msm/adsp/charger_pd` 对应实例 74。保留通道就绪回调前收到的 HELLO 和服务列表，断开时清理。若 ALS 或 TFTP 已占用回调则退出。只有服务 0x42 实例 0x4a01 的状态确认上线且 PMIC 通道可用后才发 GET。发现限时 15 秒，请求限时 2 秒，电量 30 秒后失效。协议没有查询事务号，超时后同一通道不重发。

一次性采样的 `NXBAT phase` 为 1 等待、2/3 电量待发或待收、4/5 USB 待发或待收、6 两项都有效、7 仅有电量、8 过期、9 停止。USB 在线不能推断是否正在充电。未发布 macOS 电池图标。已在[内存双端测试](../tests/nx729j_battery_sample.cpp)中验证服务通知、确认、迟到响应、丢失服务、断线和过期。

#### 旧版采样记录

[0a7f893](https://github.com/GZX0/nx729j-macos/commit/0a7f89383d07e0b7f27bdc6378446ef6c8cc1b25) 的电量探测代码晚于上述横屏版。参考 [NX729J Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L109)、[该机型补丁](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/patches/0003-power-supply-qcom_battmgr-nx729j-bypass-charging.patch)及 [Linux 6.18.66 的 SM8550 电池驱动](https://github.com/gregkh/linux/blob/v6.18.66/drivers/power/supply/qcom_battmgr.c)。平板的电池服务会配置充电电流、热管理等参数。新版 NX729J 的 macOS 构建给 `AdspProbe` 和 `BatteryProbe` 同时定义 `NX729J_ADSP`，跳过平板电池服务。

[一次性采样](../package/NxBatteryProbe.h)要求显式选择 `adsp=2` 和 `battery=1`，现有横屏菜单没有这个组合。启动 ADSP 本身会改变硬件状态，仍需独立验证。GLINK 上的采样只被动接收 `PMIC_RTR_ADSP_APPS` 通道打开事件。电池读数有效后才发出 USB 在线查询。[消息检查](../package/NxBatteryRead.h)对这两次 GET 按 24 字节小端协议核对回复。原先沿用 Linux 的整数截断，后续源码按红魔 A17 `qti_battery_charger.ko` 的 `battery_psy_get_prop` 先检查百分之一单位的原始值在 0 至 10000，再加 50 除以 100 取整数。只根据状态码 4 报告充满。断开后不重发，无回复时不等待或重试。没有充电设置、通知订阅或电源服务发布。

`NXBAT registered=1` 表示已注册接收通道。`phase=3` 等待电量，`phase=5` 等待 USB 状态，`phase=6` 表示两项都有读数，`phase=7` 表示提前停止。读数为 -1 表示未知。USB 在线不能证明正在充电。[主机测试](../tests/nx729j_battery_host.cpp)用两端实际的 GLINK 实现和内存 FIFO 验证消息与断线行为，尚无红魔 DSP 的实测读数。

### 独立电池测试项

**现有 R5 无此功能。** [打包脚本](../scripts/nx729j-wifi-image.py)默认不加电池项。优先使用 `--battery online`，可在电脑经 SSH 读数。三种方式共用同一份新内核，每个镜像只增加一种测试。示例文件名对应前述私有安装，不能换成其他设备的镜像。

```sh
python scripts/nx729j-wifi-image.py wifi5-io80211-power.img nx729j.macho battery-online.img --battery online
python scripts/nx729j-wifi-image.py wifi5-io80211-power.img nx729j.macho battery-sample.img --battery sample
python scripts/nx729j-wifi-image.py wifi5-io80211-power.img nx729j.macho battery-publish.img --battery publish
```

三种方式都保留前四项及默认关机，在关机前增加第 5 项，保留横屏、直触、日志和现有 Data。按上面顺序，菜单分别为 5785、5783、5797 字节（上限 6144），新增项参数分别为 991、983、996 字节（上限 1000）。旧内核缺少所需符号时拒绝打包。

| 第 5 项 | 行为 | 读数方式 |
| --- | --- | --- |
| `Battery SSH - manual` | 保留 R5 无线配置，等管理员手动启动采样，暂不注册电源服务 | SSH 读取 `sysctl kern.nxbat_start kern.nxbat kern.rm8` |
| `Battery sample - Wi-Fi off` | `adsp=2 battery=2` 启动 ADSP，查询 PMIC，暂不注册电源服务 | `sysctl kern.nxbat kern.rm8`。间隔约 15 秒再读，核对六项数值与 USB 插拔 |
| `Battery publish - Wi-Fi off` | 另加 `nx-batt-ps=1`。仅供前一项已验证读数后使用 | 同时用 `pmset -g batt` 核对 macOS 的外接电源、电量和充电状态 |

#### 保留 Wi-Fi 的测试流程

1. 先用新内核第 2 项复测联网和 SSH。再启动第 5 项 `Battery SSH - manual`，它保留 `wifi=5 nx-dma=1 nx-wcn-power=1 ethernet=1`，指定 `adsp=2 battery=2 als=0 nx-co=1 log-audio=1`。启动阶段不拉起 DSP。
2. 经 SSH 只读查询 `sysctl kern.nxbat_start kern.nxbat kern.rm8`。其中 `kern.nxbat_start` 为 0 表示禁用，1 待命，2 正在检查交接，3 已发起线程，4 禁止重入。线程发起后仍须核实 DSP 和 PMIC 的实际状态。
3. **尚未完成硬件验证。** 首次启动前须核对 XO、LPASS 到内存的带宽请求和 PDC6 看门狗。只有在设备所有者确认风险后才由管理员手动运行 `sudo sysctl -w kern.nxbat_start=1`。此操作可能造成掉线或黑屏。随后重复第 2 步的只读查询，间隔约 15 秒核对读数。
4. 如掉线，直接重启至**同一镜像第 2 项**，经 SSH 运行 `sysctl -n kern.nxprevbat`。该接口只导出上次测试的数值记录。[日志代码](../package/BootLog.c)在 `log=1 log-audio=1 battery=2` 时使用已有的 UFS 日志预留区，约每 2 秒记录一次，最多 64 条，覆盖约 128 秒。过早停机或写入未完成时可能没有记录。再启动一次带 `log=1` 的项会替换上轮快照。

在电脑上可用[在线工具](../scripts/nx729j-live.py)读取当前启动状态和电量（`current`），新版内核还可同时查看电源服务状态（`service`）。若测试中断，重新进入 macOS 后立即读取上轮记录（`previous`）。三条命令均只读，无需管理员权限，既不会启动 DSP，也不会显示启动标识或完整日志。已配置主机密钥验证及免交互登录时，可将连接参数换为 `--ssh USER@HOST`。

```sh
python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:FULL_FINGERPRINT --battery current
python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:FULL_FINGERPRINT --battery service
python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:FULL_FINGERPRINT --battery previous
```

WLAN 的 PCIe 数据走 MSI（SPI 141），仅 DSP 需要挂接 RSC 的 SPI 5。供电控制器 DRV2 的 IRQ_ENABLE 由多个槽共用，WLAN 使用 TCS0，DSP 使用 TCS1，触控使用 TCS2。[交接代码](../package/WifiProbe.cpp)检查触控识别、DMA、固件、无线关联和 en0 已启用，再持有 WLAN 和 Apps SMMU 锁两次读取槽状态。条件不符时不会启动 DSP。成功后保留无线供电，直到重启都拒绝变更 WLAN 的供电请求，不清除其他槽的中断。数据传输能否在采样期间保持稳定仍待真机验证。

`kern.rm8` 的 `drv2` 是首次检查快照。若只剩空闲槽 0 和 2 的 WAIT 掩码，可能显示 `st=-9 issues=5 wait=1/0/7`，同时 `irq=1/0` 或 `irq=3/0`。交接还会检查中断、版本、配置和各槽的实际状态。

#### 电池读数与隔离备选

周期模式的 `phase=6 details=1` 表示本轮六项齐全，10/11 为附加项目待发或待收，8/9 为过期或停止。刷新中可见上一轮有效读数。`percent` 是百分数，`usb` 是 USB 在线状态，`status` 的 0 至 4 表示未知、充电、放电、未充电、已满。`uv`、`ua`、`decic` 分别为微伏、有符号微安和十分之一摄氏度。接线时也可能放电。

[电源服务](../package/NxPowerSource.inc)等到两轮不同且都有效的采样后才注册。插拔时若一轮的 USB 与充电标志矛盾，则不更新服务。通道失效或有效数据过期 30 秒后撤下服务，系统可能保留缓存。全程不向充电芯片下发电流、旁路或温控设置。

**仅 PMIC 查询是只读的，启动 DSP 会改变硬件状态。** [ADSP 驱动](../package/AdspProbe.cpp)在子线程等候触控供电及芯片识别，最长 15 秒。配置冲突时 `adsp st=-5 err=-22`，等待超时时 `err=-60`，都不继续上电。[GPU 外部内存池](../package/GpuMemoryPool.cpp)额外排除 DTB 与 DSP 的整个预留区，即使启动器误报为空闲也不会把它交给显卡。尚未观察到实际重叠。

仅 `sample` 和 `publish` 两个隔离备选在启动时关闭 Wi-Fi、以太网、音频、相机、USB、环境光和视频加速。这两项无法通过 Wi-Fi 实时登录，也能在下次直接启动第 2 项后尝试读取上轮数值记录。当前没有 DSP 启动成功的真机记录。

### HyperOS 移植包与蓝牙

这里的 A17 和 RM8Pro HyperOS 4 Release 均为第三方移植包。新包的 `modem`、`bluetooth`、`dsp`、`boot`、`init_boot`、`vendor_boot`、`dtbo` 七份镜像与包内清单一致。`modem.img` 和 `bluetooth.img` 的 SHA-256 也分别与旧包保留的摘要一致。其他镜像缺少同等的旧版实物对照。清单一致不能证明包的来源或适用性。

在本地使用[固件对比工具](../scripts/nx729j-rom-compare.py)。参数可用解包目录或其 `images` 子目录。可先保存摘要，再删除旧包。清单只含限定的文件名、字节数和摘要。新包记录了 64 个 Kiwi、52 个 HMT、53 个 ADSP 和 4 个 ADSP DTB 文件，包含同内容的别名。

```sh
python scripts/nx729j-rom-compare.py --snapshot ROM_DIR > ../rom-inventory.json
python scripts/nx729j-rom-compare.py --baseline ../rom-inventory.json NEXT_ROM_DIR
python scripts/nx729j-rom-compare.py ROM_DIR NEXT_ROM_DIR
```

本机 `bluetooth_a` 与新包蓝牙镜像均为 6 MiB，FAT16 头声明 64 MiB。[专用只读挂载](../package/AdspFirmware.c)仅为这个特定布局校对两份 FAT，拒绝已分配或被引用的缺失簇。所有读取仍受实际分区长度限制。主机已通过真实镜像验证 220428 字节的补丁及板号文件。模拟板号 0x104 仅用于测试。

[蓝牙会话](../package/NxBtSession.h)按控制器版本与板号依次验证补丁和 NVM，保留第一次失败的阶段与原因，拒绝回退到通用文件。新包 7 个基础设备树和 29 个覆盖层没有改变 WLAN_EN、BT_EN、BT_SW_CTRL、WLAN_SW_CTRL 的 GPIO80、81、82、83 对应关系。[UART14 引脚](../package/BluetoothProbe.cpp)按红魔 GPIO76–79 的默认和活动偏置配置，不写平板的 SW_CTRL 设置。

红魔入口仍返回 `ENOTSUP`。尚需核对本机版本和板号、设备树中的蓝牙传输节点、UART DMA 隔离与中断、无线共享电源及关闭次序。不要直接给 R5 加 `bluetooth=1`，也不要用会触发上电的 `kern.qbt_power_on` 做查询。

### WCN7850 与远程调试

#### R5 运行记录与在线调试

2026-12-28，NX729J 12 GB / 256 GB、macOS 27.3（26C5035r），第 2 项从本机 modem 分区取固件。实测 `dma=2 st=17 ep=110717cb mhi=21 nw=4 err=0`，`qmi=00000002/00000004/000000ff/40170200 match=1 owner=1 cap=5/0000 fw=7/0 src=0`。目标能力带芯片和 SoC，省略板号。驱动为此使用 0xff。原有 Wi-Fi 服务成功取得 DHCP 地址。核对 ED25519 后已从 Windows 通过 SSH 读取内核和设备状态。只在确认原 Wi-Fi 是主服务，且此前创建的重复测试服务没有活动配置后，移除了那一项。无需在其他设备重复此操作。

| Windows 热点到手机 | 结果 |
| --- | --- |
| 信道 11，2462 MHz，−28 dBm，驱动报告发送速率 13 Mbps | 曾有 20/20 回复但 RTT 达 2.6–4.1 秒，也曾连续 28 次超时。 |
| 热点重新建立后，信道 1，2412 MHz，−23 dBm，报告发送速率最高 144.4 Mbps | 低流量下 60/60 回复，中位 9 ms。以 SSH 向计数器发送 44,998,656 字节，接收长度吻合，同期 ICMP 75/78，中位 29 ms，P95 88 ms。 |
| 移除重复服务后的低流量复测 | 电脑到手机 60/60，中位 6 ms，P95 27 ms。反向 12/12，平均 18 ms。 |
| 同一热点后续复测 | 电脑到手机 30/30，中位 6.5 ms，P95 43 ms，最大 45 ms。两次核对指纹后 SSH 登录耗时约 0.5 至 0.7 秒。 |

两次均为 2.4 GHz，未调驱动参数。热点计数清零、上行信道变化和下载负载变化同时发生，无法从中单独归因。改善发生在删除重复服务之前。日志中 DMA 分配失败为 0，观察到的接收队列没有持续积压。第 4 项未验证。

在线调试使用手机上已开启的「远程登录」。在手机本机运行 `sh /var/ngpu/net`，核对主机指纹。在电脑现有的 SSH 登录环境中运行以下命令，替换示例中的账户、地址和指纹。

```sh
python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:FULL_FINGERPRINT --wifi
python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:FULL_FINGERPRINT --wifi-link
python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:FULL_FINGERPRINT --wifi-traffic
```

`--wifi-link` 在手机上筛选最近两组中断、DMA、频率、信号、发送速率和线程计数，电脑再校验数值。也可用于已配置免交互登录的 `--ssh USER@HOST`。Windows 自带 OpenSSH 9.5 的 keyscan 遇到不支持的协商方法时，局域网模式尝试标准路径中的 Git for Windows 版本，仍要求同一主机指纹。使用 PowerShell 7 在 Windows 默认热点下运行 `./scripts/nx729j-hotspot.ps1 -Phone PHONE_IP` 可同时采样 ICMP 和接口双向速率。只连接一台客户端以减少流量干扰。统计按成功回复的系统 RTT 计算，超时单列。

`--wifi-traffic` 可在已有无线日志上提取输入阻塞、收发缓冲、TCP 乱序、硬件发送结果、接收队列、线程和中断计数。每类独立保留最近两次完整记录及毫秒时间戳，缺行不按零处理。新内核还会从当前关联的唯一缓存条目中读取 `beacon_tu` 和 `dtim_period`，不发起扫描。DTIM 为 0 代表未知。电脑端通过 `-BeaconTu 100` 可选比较 100 TU 和 100 ms 两个周期。相位集中度是成功样本在指定周期内的平均向量长度，取值 0 至 1，越高越集中。估算回复时间为发包前时间加系统 RTT，误差包含本机调度和计时精度。

后续 [ath12k 构建修正](../scripts/build-ath12k-wifi.py)只修改 NX729J 的 `dp_rx.c` 副本。空接收缓冲区上 `skb_pull` 无法前移数据指针，改用 `skb_reserve` 同时移动数据指针与尾指针，使 DMA 起点对齐到 128 字节。主机已覆盖分配、对齐和剩余长度。该改动尚未上机，不能用来解释 R5 的延迟改善。

#### 2026-12-28 · WLFW 能力应答与固件选择

R4 实机到达桌面，`dma=2 st=17 ep=110717cb bar=4 mhi=21 nw=2`。MHI 日志有 `MISSION MODE`，SPI 141 收到 8 个 MSI，QRTR 有多次收包。最后一次 686 字节的收包后出现 `qmi failed to req target capabilities:-22`。原检查在芯片、板号或 SoC 缺失或 error 非零时提前返回，`match=-1`，未进入文件选择。照片没有原始 TLV，不能凭消息长度确定缺失哪一项。此时无线接口还不能扫描。

[R5 构建](https://github.com/GZX0/nx729j-macos/actions/runs/52232442591)对应 [c260f99](https://github.com/GZX0/nx729j-macos/commit/c260f99bc3d77684d9694f711742bfbd48fbea28)。参考 [Linux QMI 返回值](https://github.com/gregkh/linux/blob/458c6079fc1d41d564c37679c8ace02cd83ee817/include/linux/soc/qcom/qmi.h#L92-L102)、[ath12k 的板号处理](https://github.com/gregkh/linux/blob/458c6079fc1d41d564c37679c8ace02cd83ee817/drivers/net/wireless/ath/ath12k/qmi.c#L2886-L2904)和 [SM8550 CNSS2](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8550/blob/0241347436d48df011e2a6f6fe2d8740c26a379c/vendor/qcom/opensource/wlan/platform/cnss2/qmi.c#L800-L838)。R5 在当前事务上核对响应类型、0x0024、长度、结果、字段边界、重复身份字段及 Linux 解码值。要求成功结果和芯片身份。成功时单独记录 error。省略板号时使用协议默认值 0xff，省略 SoC 时只接受同一 PCIe 端点实测的 0x40170200。未知的显式值不会被覆盖。

| 菜单项 | 无线固件与适用条件 |
| --- | --- |
| 1、3 | 保留原有的两个 Wi-Fi 关闭选项。 |
| 2 · macOS - WCN7850 R5 | 使用本机 `modem_a`（A17 格式）。只对 0xff 使用 88,704 字节的 `image/kiwi/bdwlan.elf`。其余编号仍按完整板号和摘要匹配。 |
| 4 · macOS - R5 Linux Wi-Fi | 仍启动 macOS，增加 `nx-lfw=1`。仅当 PCI 标识和子系统均为 `17cb:1107`、芯片 2、系列 4、板号 255 和 SoC 匹配时使用完整的 [linux-firmware 套件](../firmware/wcn7850/manifest.json)。只从已校验的归档里读取 PCI 监管数据。原始板数据是独立的 88,760 字节 `board.bin`，归档中的同名板号已被平板工具替换，不能使用。 |

一次开机只使用一套文件。任何校验或下载失败均不自动切换。两项共用内核与原有 Data，无需重装。第 4 项等候附加包安装最多约两分钟。R5 主机测试覆盖 54 个 A17 编号文件、默认板文件、两条路径的缓存隔离、菜单及诊断解析。另以 24 个合成的 686 字节应答核对 Linux 解码器。第 2 项的实测见上。

`sysctl kern.wcn` 第四行的 `cap` 为字段掩码与 error，位值 1、2、4 分别表示原始芯片、板号和 SoC 字段存在。`src=0` 选 A17，`src=1` 选 linux-firmware，`sub` 为 PCI 子系统。仅在进入板型选择后才有 `match=0` 或 `1`。`fw` 斜线后为当前步骤返回的负错误码或 0。

| fw 步骤 | 状态 |
| --- | --- |
| 0、1 | 尚未查询、正在查询目标能力或查询失败 |
| 2、3、4 | 按序发送监管数据库、板数据、M3 微码 |
| 5、6、7 | 等待固件、启动 ath12k 核心、核心启动成功 |

核心启动后继续看 `nw=4`、`scans` 和 `bss`。热点列表、加入 WPA2、DHCP 地址、SSH 连接分别验证。

#### 2026-12-28 · 独立 DMA 与 AirPort

实机运行 R3 后可以进入桌面，但 Wi-Fi 仍打不开。最近一次输出为 `dma=-16 st=-20 ep=00000000 bar=0 mhi=-11`，并报告 `pick=6/6/1/1 fail=86010 diff=60 skip=0 ctl=2792e310/00000000 fsr=00000000`。这次已经选中第 6 个槽和上下文 6，CBAR 和 CBA2R 也已通过回读。偏移 `0x86010` 是该上下文的 TCR2，写入 `0x38001` 后读回 `0x38061`，还没启用翻译或给无线芯片上电。

**[WCN7850 R4](https://github.com/GZX0/nx729j-macos/actions/runs/52224481223)** 使用 [633e2a1](https://github.com/GZX0/nx729j-macos/commit/633e2a152242bc97ce9a469ed1694efbcd2efc50)。[Arm IHI 0062D.c §16.5.39](https://documentation-service.arm.com/static/5f900d34f86e16515cdc08fb) 将差异位 5 和 6 定义为 TBI0 和 TBI1，仅影响能提供完整 64 位带标签地址的翻译请求。[一加平板的 SMMU 测试](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/d7b245c2afa000cd04b77f16fe15f2c652eb08b1/drivers/soc/usb/host/Sm8750UsbHost/tests/smmu_identity_host.cpp#L27-L39)也覆盖了这一读回值。红魔使用 32 位无线 IOVA，UBS=1，SEP=7。首次只接受这两个完整值，启用前和发布各阶段严格核对首次读数。选中并复查空闲上下文后，先清除残留的 SCTLR，再切到 VA64。主机模拟在相同的 TCR2 条件下复现 R3 的 `-16`，R4 得到 `dma=2`。这项模拟未进行无线传输。

R4 的 `sysctl kern.wcn` 第三行末尾增加首次回读的 `tcr2`，第四行的 `qmi` 按序为芯片、系列、板号和 SoC。只缓存首次完整能力回复。`match=-1` 表示尚未记录，0 表示固件选择器拒绝，1 表示通过板型匹配。后续文件读取和固件启动仍可能失败。`owner` 约每 30 秒更新，-1 表示尚无样本，0 表示采样时没有控制会话，1 表示有会话。没有输出会话编号、热点名称和凭据。

实机运行 [R2](https://github.com/GZX0/nx729j-macos/actions/runs/52197611058) 后可以进入桌面。新一轮读到 `cr=002e0406 id=4c017e69/60000046/00005111`，已通过硬件识别，但 `dma=-6 st=-20 skip=4`。R2 对未路由的可选上下文要求整个 SCTLR 为零。根据这次的返回路径，候选的翻译位 M 已关闭，SCTLR 仍有其他位置位。这个版本没有读取这些候选的 FSR、TLBSTATUS 和 TTBR 低字，不能据此判断它们可用。

**[WCN7850 R3](https://github.com/GZX0/nx729j-macos/actions/runs/52217772617)** 使用 [6db2488](https://github.com/GZX0/nx729j-macos/commit/6db2488c0d67579e600f9da27f97f26ae53d35ed)。按 [Arm IHI 0062D.c，页 16-300、316–320](https://documentation-service.arm.com/static/5f900d34f86e16515cdc08fb)，候选需关闭翻译、故障报告和故障中断。四次扫描与写入前复查原控制字，同时排除已有路由、非空页表、忙碌和故障状态。FSR[10:9] 为只读格式，启用 VA64 后允许无故障的 `0x400` 或零。SCTLR 启用时允许硬件将 SHCFG 整个字段或 ASIDPNE 提示读回为零，仍要求专用 ASID 和 VMID，发布过程中每次复查的控制字必须完全相同。

R3 在第三行追加 `ctl=初始值/启用读回值 fsr=最近读数`，均为十六进制。若未选中，初始值来自最后检查的可选上下文。未读到的字段显示零。第三行只用交接时保存的数据，不会在桌面阶段再次访问 SMMU。R3 的 `skip=4` 表示 M、CFIE 或 CFRE 仍有置位，`skip=40` 表示格式位之外的 FSR 非零。两项可与其他跳过原因叠加。

**WCN7850 R2** 使用 [0b7b549](https://github.com/GZX0/nx729j-macos/commit/0b7b5493df558ae39c4b8681a4c5e39520d788bf) 的内核。在上一版 [c264ba2](https://github.com/GZX0/nx729j-macos/actions/runs/52192384075) 中，实机已进入桌面，`kern.wcn` 为 `dma=-3 st=-20 ep=00000000 bar=0 mhi=-11 nw=0`。这是第一次读取 CR0、IDR0、IDR1 和 IDR2 后拒绝配置，当时未记录具体原始值。无线工作线程因此提前返回，尚未请求供电，`ep=0` 不代表无线芯片消失。

R2 根据 [Arm IHI 0062D.c §9.6.3，页 9-197](https://documentation-service.arm.com/static/5f900d34f86e16515cdc08fb) 修改识别条件。CR0.MemAttr[19:16] 复位值不确定，且仅在 MTCFG=1 时用于旁路。要求 MTCFG=0，忽略这四位的跨启动差异，保留 CR0 其余 28 位和三个 ID 寄存器的精确检查。只要同一次交接中完整 CR0 发生变化，就停止发布。尚无法从上一版照片判断实际差异是否仅在该字段。另按手册页 16-333 为禁止遍历的 TTBR1 选用有效的 4 KiB TG1 编码，继续检查写入和读回。

R2 的 `sysctl kern.wcn` 第三行只读启动时缓存。字段 `cr`、`id` 为该次检查读到的 CR0 和三个 ID。`pick` 依次为匹配槽、上下文、ASID 和 VMID。`fail` 是已记录的失败寄存器偏移，`diff` 是读回值与预期值的按位异或，页表基址差异被隐藏。两者为零也可能是一般性检查拒绝。`skip` 按位累计跳过候选的原因，位 0–8 对应未清空的 SMR、S2CR、SCTLR、CBAR、CBA2R、TTBR 高字、FSR、TLBSTATUS、TTBR 低字。它只记录候选筛选过程，非零不代表启动失败。

在已出桌面的 `wifi5-io80211-power.img` 上，选择第 2 项 Link 后实测 `st=17 ep=110717cb mhi=-11 nw_st=0 scans=0`。此处已经完成 PCIe 配置读取和芯片版本检查。旧版在打开总线主控前因无线 DMA 窗口未就绪而退出。原来的 `en0` 也承担 TimeSync，单凭接口存在无法判断 Wi-Fi 是否可用。

从内核 `c264ba2` 开始，第 2 项 **macOS - WCN7850** 用 `wifi=5 nx-wcn-power=1 nx-dma=1 sheng-video=0 log-wifi=1` 启动。第 1、3 项仍使用 `wifi=0`。三个启动项共用 Apple 设备树，按 [本机 DTS](../dts/nx729j.dts) 增加 `/arm-io/wlan`。只有无线工作线程负责填入地址，节点本身没有寄存器或电源操作。保留横屏、全面屏、触摸和原 Data。

[本机重打包](../scripts/nx729j-wifi-image.py) 仅接受固定摘要的私有基线和与该安装匹配的内核。它校验原 GPU 固件、设备树、菜单参数、两份 FAT、FSInfo 和重压缩结果。使用 `python scripts/nx729j-wifi-image.py wifi5-io80211-power.img nx729j.macho wifi-wcn7850.img`，再用 `python scripts/check-nx729j-boot.py wifi-wcn7850.img` 检查传输镜像。请勿分发带本机标识的镜像。

[早期回调](../package/NxWifiAttach.inc) 仅在 NativeUfs 交接时借用 Apps SMMU 寄存器映射，在 PCIe 域下电期间为 SID 0x1401 分配 96 MiB 连续内存。[选择器](../package/NxWifiSelect.h) 排除冲突路由、保留上下文和使用中的标签。[发布流程](../package/NxWifiStream.h) 先核对页表、未映射区、上下文读回和失效同步，最后才发布流。不会将软件读回计作 ATOS 成功。驱动还需通过实际传输验证。

进桌面约一分钟后，先看菜单是否列出附近热点。需要定位时只读运行 `sysctl kern.wcn`。以下状态按阶段解读。

| 观察结果 | 判断与下一步 |
| --- | --- |
| `dma=0` 或持续为 `1` | 检查菜单参数、早期回调或准备超时。 |
| `st=-20 mhi=-11` | 驱动未取得可用映射。看 `dma` 的负值，-4 为 SID 重叠，-6 为无可用上下文，-11 为 PCIe 状态或页表检查失败，-15 为 CBAR/CBA2R 读回失败，-22 为参数冲突，-23/-24 为缓冲区或页表内存检查失败，-27 为未取得锁。 |
| `dma=2` | 已发布独立翻译配置。后续若 `st=-9` 检查电源请求，`st=-16` 检查链路训练，`st=-19` 检查请求者到 SID 的映射。 |
| `st=17 ep=110717cb bar=4` | 已进入无线协议栈。检查 `mhi`，-2 表示未取得 AMSS，20 表示启动中，21 表示 PCI 驱动入口返回成功。 |
| `nw=2` 长时间未变 | 检查固件与板号匹配，可运行 `sysctl -n kern.unixnu_wifi_log \| grep 'NXWCN chip='`。 |
| `nw=4` | 主线接口就绪。若 `scans=0`，用 `sysctl -n kern.unixnu_wifi_log \| grep 'control owner' \| tail -1` 核对认证服务是否持有控制会话。完整无线日志可能含网络名称，无需公开。 |
| `bss>0` | 已发现网络。首次关联优先使用 WPA2-Personal。实际加入网络和取得地址后，在本机运行 `sh /var/ngpu/net` 检查局域网地址和 SSH 监听。 |

取得地址后可在电脑上用 `python scripts/nx729j-live.py --connect USER@IP --fingerprint SHA256:... --wifi` 读取相同的状态，兼容 R1 至 R4 的两行、三行和四行格式。将参数替换为本机账户、手机局域网地址和手机显示的完整 ED25519 主机指纹。密码由 OpenSSH 在本地提示输入。已配置主机密钥验证和免交互登录时，可用 `python scripts/nx729j-live.py --ssh USER@HOST --wifi`。两个入口均只取 `kern.wcn`，不采集热点名称或连接凭据。

#### 早期探测和固件清单

在开发机本地运行 `python3 scripts/nx729j-wcn-inventory.py bluetooth.img modem.img`，可按大小和摘要汇总红魔 A17 的 HMT、Kiwi 固件。只读取两个本地 FAT16 镜像，不解包、不选择板号、不触碰手机。该版本的蓝牙镜像省略了未分配的尾部，检查器仅接受缺失簇全部空闲的情况。该检查器独立于内核。后续蓝牙专用挂载逻辑见[移植包与蓝牙](#hyperos-移植包与蓝牙)。

A17 样本中的 45 个 `hmtnv20.bXX` 别名对应 8 份不同数据，54 个 `bdwlan.eXX` 的内容各不相同。不能按文件名、尺寸、默认别名或 GPIO 状态推断本机板号。首次加载前仍需匹配控制器版本与板号。蓝牙和 Wi-Fi 共用部分电源，当前保持控制器关闭。

[Hamilton 蓝牙](../package/NxBtFirmware.c)目前仅在开发机上按版本响应与完整板号选择补丁和 NVM。[Kiwi Wi-Fi](../package/NxWifiFirmware.c)已接入无线固件回调，实机进展见上方 WLFW 记录。

**红魔固件加载**分三个阶段。先由[只读 UFS 入口](../package/AdspFirmware.c)用独立分区和 FAT 缓存读取 `modem_a`，按 ELF 结构、长度和摘要校验本机固件。再由[加载器](../package/NxWifiLoader.h)按实际 PCI 标识及 TCSR 硬件版本决定能否向 MHI 提供 AMSS。最后由 [ath12k 的 QMI 接口](../scripts/build-ath12k-wifi.py)在收到 WLFW 0x0024 成功回复后检查芯片、系列、SoC 和完整板号。R4 及更早版本要求每个字段都存在，R5 的规则见上表。换板号、读错、校验失败均停止对应文件加载。

比较自有安装包与 A17 时，平板 AMSS 为 6,090,816 字节，A17 为 6,008,896 字节。两份 M3/PHY 文件都是 299,660 字节但载荷不同。驱动使用 A17 的完整 `amss20.bin`、`phy_ucode20.elf`、`regdb.bin` 和对应的 `bdwlan.eXX`，按原长度交付给驱动。主机测试覆盖加载顺序、错误回复、缓存复用及拒绝平板回退。文件匹配仍需实机确认固件协议和射频校准兼容。

可选的本地测试变量 `NX729J_ADSP_MODEM`、`NX729J_WIFI_IMAGE` 均指向自有的原始 A17 modem.img，`NX729J_BT_IMAGE` 指向 bluetooth.img。使用 C11、C++17 编译器及图形启动命令所需的 Python 包，在仓库根目录运行 `python -B -m unittest discover -s tests -p "test_nx729j*.py"`。实测校验了蓝牙补丁、45 个 NVM 路径与 Wi-Fi 的 AMSS、PHY、REGDB、54 份 BDF。请勿提交固件镜像或私人日志。

[Linux 项目](https://github.com/KFCheems/nx729j-mainline-linux/tree/fcd37871e01c5fca37d1fb2859a54469647ed132)已报告 Wi-Fi 可用。设备树和红魔 A17 中设备 ID 为 `17cb:1107` 的配置指向 PCIe0，WLAN_EN、BT_EN 和 PERST# 分别接 GPIO80、81、94。移植包设备树中另有其他器件的配置，不能只按节点名选择。

| 供电 | 现有平板驱动 mV | 红魔 A17 1107 静态配置 mV |
| --- | ---: | ---: |
| S5G | 850 | 1000 |
| L15B | 1800 | 1800 |
| S2G | 850 | 980 |
| S4E | 950 | 950 |
| S4G | 1300 | 1350 |
| S6G | 1860 | 1900 |

上表用来识别差异。移植包另有 PDC 动态请求。S4G 还为 UFS VCCQ 供电，L1E 和 L3E 涉及 UFS PHY，L15B 也用于 USB 中继和音频。NX729J 构建已拒绝调用旧平板的开关接口，避免出错时移除共享供电。原始附加包中的无线认证服务保留。[平板 BDF 生成器](../scripts/sheng_wifi_bdf.py)改写过的条目不能当作红魔校准数据。

[供电控制原型](../package/NxWcnPower.h)使用模拟后端，依据 [Linux WCN7850 时序](https://github.com/gregkh/linux/blob/v6.18.66/drivers/power/sequencing/pwrseq-qcom-wcn.c)和 [RPMh 驱动](https://github.com/gregkh/linux/blob/v6.18.66/drivers/regulator/qcom-rpmh-regulator.c)。在确认继承的共享电压和休眠时钟后，仅对已取得独占控制权、能精确恢复原请求的 S5G 和 S2G 发起请求。拉高 WLAN_EN 后至少等待 100 毫秒。超时或失去控制权时不继续写。仍需确认 PMIC 各页、处理器原始请求、PDC 仲裁及引脚控制，主机测试不证明实际供电已工作。

[SPMI 采样](../package/NxWcnSpmi.h)通过 EE0 的观察通道发送读命令，只映射仲裁器 core、cnfg 和 observer。没有映射外设写通道，不写稳压器或 GPIO。旧 SPMI 版的九个候选页按位 0 至 8 排列，为 `6a7 14e 69e 4a4 6a4 6aa 440 442 0ba`。前六个候选对应上表，随后是 PCIe PHY 的 L1E、L3E 和 PMK8550 GPIO3。红魔参考设备树确认了 PMIC 的 SID，具体稳压器页号仍需核对。重复的 APID 无法消歧、类型不符或连续两次读数不一致时，该页不会计入有效掩码。请求超时后不继续发命令。依据 [Linux 的 SPMI 调压器类型](https://github.com/gregkh/linux/blob/v6.18.66/drivers/regulator/qcom_spmi-regulator.c)和 [GPIO 类型](https://github.com/gregkh/linux/blob/v6.18.66/drivers/pinctrl/qcom/pinctrl-spmi-gpio.c)判断可读取哪些寄存器。

[启动供电设置读回](../package/NxWcnVrm.h)参考 [Linux rpmh_read](https://github.com/torvalds/linux/commit/edbafe65eef2b58625db1e113fbbfb1fe10c0291)、[RSC 控制器](https://github.com/torvalds/linux/blob/a79543c10b2022bbe6bc557a4c2f945f3b959e9e/drivers/soc/qcom/rpmh-rsc.c#L509)和[调压器](https://github.com/torvalds/linux/blob/a79543c10b2022bbe6bc557a4c2f945f3b959e9e/drivers/regulator/qcom-rpmh-regulator.c#L554)。目前只在主机模型中运行。原入口只查询 S5G、S2G，扩展入口加入 S6G、S4G 和 L1E。仅接受命令数据库中明确标为完整 VRM 的电源，拒绝只能开关的 XOB。扩展只影响读地址，供电写入白名单不变。对 RSC v3 使用无 WRITE 位的单条读命令，两轮读电压、开关和模式，等待每次新中断，收回请求前读取响应。稳定的资源值仍不能单独证明是可恢复的应用处理器原始请求。尚未将 TCS0 的独占和 IRQ 分派接入手机。SPMI、Link 和 Wire 菜单均不会触发这组事务。

[PCIe 端点](../package/WifiProbe.cpp)的独立 MHI 与 ath12k 路径共用芯片和 TCSR 检查。只有 `17cb:1107`、HW major 2、正确 BAR 和独立 DMA 窗口通过检查后，才允许端点发起总线事务。平板路径由 UFS 初始化无线流，842c627 起端点还要求每个 4 KiB 页均通过硬件翻译查询。Wire 真机不支持这项可选查询。[红魔补丁](../patches/nx729j-ufs.patch)已从 macOS 27 构建移除平板的临时无线直通和该查询，不触碰原有存储流。早期 Wire 菜单使用 `wifi=1`，不会启用端点。主机测试使用模拟 PCI 配置空间。正式固件回调只在 UFS 尚未就绪时等待，最多重试 12 次，每次间隔 500 毫秒。

[51927889133](https://github.com/GZX0/nx729j-macos/actions/runs/51927889133) 已编出 Kiwi 内核。本机解密结果与构建端摘要一致。将本机 GPU 固件合入后重打包，已独立比对引导固件、设备树、菜单、原有 Data 种子、内核和全部 374 个附加文件。尚未刷入真机。

[51935616496](https://github.com/GZX0/nx729j-macos/actions/runs/51935616496) 使用 macos-15 在 [1a05c29](https://github.com/GZX0/nx729j-macos/commit/1a05c2931858dd578e054177297f051a3e8d3efc) 编出 SPMI 版。已在本机校验加密产物和原内核摘要，合入本机 GPU 固件，得到 71,274,496 字节的启动镜像。独立解包对照了整份内核、两个设备树、UEFI、Data 种子、FAT 和 374 个附加文件。菜单三个系统项的参数长度为 962、993、996 字节。主机端 138 项测试通过。已在真机启动到桌面。

SPMI 版第 2 项实测 `amss=6008896`，本机 modem_a 无线固件已读出并校验，尚未送入 WCN7850。PCIe0 和 PHY 为 1/1，九个时钟都停，GPIO80 仍为输入。USB 两域为 2/2，五个时钟均未报告停止，不能推断 USB 已枚举。SPMI 有效页掩码为 `12d`，失败页为 `d2`。S5G、S2G 均未使能。S4E、S6G 已使能，原始选择值为 `0x3c4`、`0x740`。未读到的页不能按零伏处理。

第三方 HyperOS 移植包 A17 和 [红魔 Linux 设备树](https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L941-L950) 均要求 PMK8550 GPIO3 使用 func1 输出、VIN0、无偏置。实际读到 `clk=800000/4`，即总使能已开、输入、GPIO、下拉。按 [Linux 的 LV/MV 字段](https://github.com/gregkh/linux/blob/v6.18.66/drivers/pinctrl/qcom/pinctrl-spmi-gpio.c#L612-L651)，目标字段为 `800001/205`。即便路由符合也要独立验证振荡。[时钟路由原型](../package/NxWcnClock.h)只在模拟的独占、收发器静止、类型及驱动强度已确认时，从已知状态切换，逐步读回，结束时恢复原设置。任何一步失败后不自动重试。尚未接入硬件写入。

[供电交叉检查](../package/NxWcnReadiness.h)在主机测试中将 SPMI 采样与独立的电源状态核对。EE0 所有权不能证明应用处理器的原始请求。L15B、S4G、L1E、L3E 均待核实，涉及 UFS 和 USB。移植包中 S4G 请求为 1350 mV，主线 FT525 的 4 mV 档位对应 1352 mV。两者都不能直接当作本机原始选择值。一加 [CNSS 电源处理](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8550/blob/0241347436d48df011e2a6f6fe2d8740c26a379c/vendor/qcom/opensource/wlan/platform/cnss2/power.c#L475-L488) 解除的是消费者的请求，不能直接关闭共享供电。

[51948070629](https://github.com/GZX0/nx729j-macos/actions/runs/51948070629) 使用 macos-15 ARM 构建 [df3cd88](https://github.com/GZX0/nx729j-macos/commit/df3cd880556b13399a97830c7a051f2d4a483ff5)。本机验证构建产物后合入 Adreno 固件，得到 71,274,496 字节的 Link 启动镜像。已独立解包核对 UEFI、DTB、ADT、FAT、原 Data 种子、完整内核、374 个附加文件和全部菜单参数。主机 158 项测试通过。该镜像不包含后续独立开发的 USB 流映射，也不注册串口节点。

此前 [51944068076](https://github.com/GZX0/nx729j-macos/actions/runs/51944068076) 因 ARM 构建机容量不足超时。[51945791251](https://github.com/GZX0/nx729j-macos/actions/runs/51945791251) 在 Intel 构建机上通过 Xcode 目标检查，但 Homebrew 未提供当时 LLVM、LLD 的 Intel macOS 预编译包，安装工具阶段已手动取消。尚未验证 Intel 交叉编译产物。

Link 第 2 项已经在红魔 8 Pro 进入 macOS 桌面。本机无线固件长度 6,008,896 字节，校验通过。PCIe0 和 PHY 仍为 1/1，下电。供电和时钟共九页，稳定读出八页，只有与 UFS VCCQ 共用的 S4G 两次读数不一致。S5G 和 S2G 仍未使能。L15B、L1E、L3E、S4E 和 S6G 的原始选择值依次为 1800、896、1200、964、1856。GPIO3 类型为 0x1012，归 EE0，仍配置为输入和下拉。仅凭这些值不能推断共享电源请求的归属。

USB 的两个电源域均上电，PIPE 和两个参考时钟均符合预期。DWC_usb31 处于设备模式，已停机且空闲，输入和输出各有 16 个端点，含 EP0。单口 ACM 的端点数量够用。还没有证据表明 USB 已枚举、DMA 可用或有物理 VBUS。

第三方 HyperOS 移植包 A17 的 regulator-ocp-notifier 还给出了 1cf、4c1、4c3 到 L15B、L1E、L3E 的对应关系，可与实测交叉验证。该包的 S5G 和 S2G 初始设置都是 852，S6G 初始设置为 1856，恰好吻合这次读到的三个选择值。它们与无线工作时要求的 1000、980、1900 不同。L1E 在 A17 中的整轨范围为 880–912 mV，PCIe0 的请求为 880 mV。当前选择值 896 与这个请求不同，不能为此降低共享供电。原型仍保持保守限制，不自动启动。

[高通对 RPMh 读回的说明](https://patchew.org/linux/20260801-b4-read-rpmh-v5-v6-0-9fcb54928523@oss.qualcomm.com/)和 [SM8550 调压器驱动](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8ffab7a58e035ee04705b16cdfced494b1/drivers/regulator/rpmh-regulator.c#L677-L764)区分应用处理器的请求与 PMIC 聚合结果。A17 的三个活动 TCS 都属于 DRV2。换用另一条命令序列不能分离原始请求。扩展入口两轮共 30 条只读命令，检查所有活动 TCS 的等待掩码、状态和中断，在模拟环境里遇到超时或未知完成状态就停用本次事务。上电前仍需有可信的请求记录与独占时段，能在退出时恢复原始请求。

**Wire 版的第 2 项**

[51953318700](https://github.com/GZX0/nx729j-macos/actions/runs/51953318700) 在 macos-15 ARM 构建 [abfce96](https://github.com/GZX0/nx729j-macos/commit/abfce961172c994a0dc2e4636e59f6768905607c)。本机已校验加密产物，合入本机的 GPU 固件并生成 71,282,688 字节的启动镜像。独立解包确认引导固件、DTB、ADT、FAT、完整内核、Data 种子、374 个附加文件及三项启动参数，保留 Link 回退版本。这台红魔已用第 2 项进入桌面，实测结果见下文。后续 [ccda8e3](https://github.com/GZX0/nx729j-macos/commit/ccda8e3f6de879067dd94a3a8c1c09d9f185edff) 和 [1200767](https://github.com/GZX0/nx729j-macos/commit/120076730aa7daac2415d6ac27532615b4700dfb) 的主机代码包含 USB 启动流程和五路 RPMh 读取原型，167 项测试通过。两项原型都未随该镜像启动。

`macOS - NX729J Wire` 使用 `nx-kiwi=4`，保持 `wifi=1 nx-rails=1 usb=0 adsp=0`。第 1、3 项保持原来配置。运行 `sysctl kern.rm8` 可一次取得两条路径的状态。只需最后从 `spmi` 到 `sid` 的几行，避免拍入其他窗口。新字段含义如下。

- `s4g` 只在 S4G 初始同类型读数变化时出现。保留前两次的原始值，从高到低为状态、使能、选择值高字节及低字节。最多再读两对。总线超时即停止 SPMI 读取。后续一致仍保留首轮失败，不能把无效选择值解释成零伏。
- `wire` 中的 `aux` 用第 16 位标记 GPIO3 双采样成功，低 16 位依次为 DTEST 和驱动配置。[设备状态检查](../package/NxUsbWire.h)只在已识别的 3.1 控制器已停机、空闲并具备所需端点时读取 GSTS、GHWPARAMS1/6/7、事件计数、三个 QSCRATCH 字段和 `fifo` 容量。重复读取并核对时钟。状态 2 仅表示两轮一致。内部会话标志无法证明线缆连接。
- `sid` 只在 `wire st=2` 后检查，要求实际取得共享锁。[选择器](../package/NxUsbSelect.h)检查红魔 USB 流 0x40 是否已被精确匹配或掩码覆盖。状态 2 表示发现可供后续复核的槽、上下文和 ASID，−1 至 −7 依次表示锁或映射失败、读取失败、硬件布局不符、已有匹配、缺槽、缺上下文、缺 ASID。释放锁即放弃候选。没有预留资源、编程页表或改动现有路由。

该配置不改 PMIC 设置，不启用射频或 USB 串口，无法建立 SSH 连接。

#### Wire 真机结果

- 本机固件读取和校验成功，尚未传给 WCN7850。PCIe0 和 PHY 的电源状态仍为 1/1，S5G 和 S2G 均未使能。GPIO3 的 DTEST 为 0，驱动配置为 1。实测 `800000/4` 是下拉输入，A17 要求 `800001/205` 的睡眠时钟输出。引脚使能不等于时钟已运行。
- S4G 首次读到 `87800518`、`8f800518`，复核一次为 `87800518`。只有状态位 3 变化，使能值 0x80、状态位 7 和选择值 1304 保持一致。根据高通 [SMPS](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/smps/src/pm_smps_driver.c#L224-L266) 和 [电源算法](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/pwr/src/pm_pwr_alg.c#L568-L597)，0x1c11 对应 FTS525，两次状态均有就绪位，0x40/41 对应 1304 mV 请求，与 A17 初值一致。第 3 位含义未知，尚缺 0x42/43 实际生效档位，未测量电压。S4G 与 UFS VCCQ 共用，保留异常标志，不调整电压。
- USB 控制器已停机，事件计数为零。TX0/1/2 容量为 67/781/131 字，RX 为 787 字，独立 RAM 容量为 3462 和 2208 字。单口 ACM 的复位前容量检查通过。`QSCRATCH` 为 `4/10000000/0`，不能证明物理供电和数据连接。
- 实测 `sid st=-3` 来自旧版对 `IDR0.ATOSNS=1` 的拒绝。旧版未扫描匹配组，无法判断 SID 0x40 是否可用。该实现仍支持一级翻译，有 105 个匹配槽和 70 个上下文。参见 [Arm IHI 0062D.c §4.1.1](https://documentation-service.arm.com/static/5f900d34f86e16515cdc08fb#page=126) 和 [Linux arm-smmu](https://github.com/torvalds/linux/blob/a79543c10b2022bbe6bc557a4c2f945f3b959e9e/drivers/iommu/arm/arm-smmu/arm-smmu.c#L1393-L1397)。

#### Wire 之后的代码，尚未刷入

[红魔无线页表](../package/NxWifiDma.h)使用第三方 HyperOS 移植包 A17 的 `pcie@1c00000/pcie0_rp/cnss_pci0/cnss_pci_iommu_group0`。设备 01:00.0 对应流 0x1401，IOVA 池从 0xa0000000 开始，大小 256 MiB。测试窗口 96 至 128 MiB，L1 索引 2，L2 从 256 开始，2 MiB 块。只在主机内存中构建并核对全表和未用项。独立映射的发布还需要受控的 ASID、VMID 隔离、缓存一致性和实际传输验证。未用软件检查冒充硬件 ATOS 成功。

[启动采样](../package/WifiProbe.cpp)对 `2c0406/4c017e69/60000046/5111` 允许只读查找，跳过不支持的 AT 寄存器。上游 [NativeUfs.cpp](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/NativeUfs.cpp#L1638-L1646) 记录过较晚读取流寄存器会卡死。新代码仅在 `wifi=1 nx-kiwi=4` 的早期交接中借用现有映射，取得共享锁后采样。稍后仅在控制器就绪时报告缓存结果，缺少锁或回调时不重试。实际使用前仍须重新核实独占权。

同一模式下，若 SPMI 观察通道正常，会附加 `port` 行。[受电状态采样](../package/NxUsbSense.h)只接受 PM8550B 的 0x5147 和 Type-C 页 0x02ae，双读核对后才返回状态。参考 [Linux PM8550B](https://github.com/torvalds/linux/blob/a79543c10b2022bbe6bc557a4c2f945f3b959e9e/arch/arm64/boot/dts/qcom/pm8550b.dtsi#L35-L60) 和 [Type-C 驱动](https://github.com/torvalds/linux/blob/a79543c10b2022bbe6bc557a4c2f945f3b959e9e/drivers/usb/typec/tcpm/qcom/qcom_pmic_typec_port.c#L376-L431)。真机 USB serial 版的快照显示 \`port st=2 model=5147 kind=2ae own=2 sink=2 sm=19 misc=a9\`。其中 VBUS 检测和消抖位置为 1，但 \`sm=19\` 没有 VSAFE5V 位，\`misc=a9\` 还带通用 PMIC 水状态位。首版驱动因此返回 \`acm st=-3 vbus=0\` 并停止在串口启动前。后续代码按 Linux 被动 sink 语义允许已连接、去抖、VBUS 检测、无 VBUS 错误且无 VSAFE0V/低电压标志的状态，仍不写 PMIC 或主动供电。桌面命令读取开机快照，不提供实时 VBUS 证明。

触摸的 L14B 启动请求会设置 TCS2 的等待掩码 7。公共收尾函数不清除此字段，可能阻止后续无线电源请求。[收尾原型](../package/NxTouchVote.h)仅在原持有者确认三条命令完成且仍独占时恢复其原零值。触摸线程仅在显式指定 `nx-rsc-owner=1` 且满足独占条件时执行该逻辑，当前 USB 和 Wire 档均未指定。无线驱动不能代其清理。

后续开发分支在独立 Wire 档位新增两项只读结果。两者都不在 `06628c3` 的 USB 镜像内，也不会随 USB 模式启动。

- [S4G](../package/NxWcnS4g.h) 限定 0x1c11，比较两轮请求值和有效档位。依据高通 [VSET_VALID](https://github.com/mobstyle10-arch/BOOT.MXF.2.5.1/blob/c60ac2f1da8da430f246da52f375e1d986e77349/buildpath0/boot_images/boot/QcomPkg/Library/PmicLib/drivers/pwr/src/pm_pwr_alg.c#L720-L745) 增加 `vset` 行。状态 -9 表示请求与应用档位不符，-10 表示仅 STATUS 位 3 波动。任一结果都不会覆盖原供电采样、放宽准入或批准调压。
- [DRV2](../package/NxWcnDrv2.h) 在共享锁内双读 16 个寄存器，报告 `drv2` 行，包括三个活动 TCS 的 WAIT 掩码和中断状态。采样可能早于触摸启动。观察到空闲也不能推断中断路由已建立、没有其他使用者或允许上电。不绑定 SPI5，不清 WAIT、IRQ 或命令寄存器。参考 [SM8550 RSC](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/c462ef8f/drivers/soc/qcom/rpmh-rsc.c)。

**Link 版的真机步骤**

选择第 2 项 `macOS - NX729J Link`，进桌面后用 `sysctl kern.rm8` 读取最后四行 `gcc`、`spmi`、`pages`、`usb`。无需 sudo、重置 Data、切换 PE 或重新开启远程登录。第 1、3 项均关闭无线和 USB 探测。该版的第二项参数为 `wifi=1 nx-rails=1 nx-kiwi=3 usb=0 adsp=0`。只读硬件寄存器也可能触发总线异常。

依据 [S23 同代 PMIC 读数](https://github.com/MahanYTT/s23-windows-11/blob/11249a83ab560a87d3260068455cb22ccbd30584/docs/archive/PCIE0_PROBE_AUDIT.md#L48-L60) 和 [一加项目的 LDO 选页](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/99d7077fe9ae0889d7c428395dc91a27b5b6fb83/drivers/soc/usb/Sm8750Dwc3/UsbCold.h#L119-L135)，将 L15B/L1E/L3E 的候选改为 1cf/4c1/4c3。保留 S4G 6a4。新版 `pages` 的顺序为 `6a7 1cf 69e 4a4 6a4 6aa 4c1 4c3 0ba`。每页三位错误码从最低位开始排列，1 缺映射、2 映射重复、3 超时、4 通道错误、5 类型错误、6 读数变化。4 包括失败、拒绝、丢弃。另有 EE0 归属掩码和类型/子类型。`scripts/nx729j-status.py` 可解析旧报告及 10、11、14、15 行格式。

[USB 交接采样](../package/NxUsbHandoff.h)检查 GCC、复位、PIPE 和参考时钟，连续两次满足条件才映射 DWC3 核心。仅读身份和模式，确认设备模式后再读端点能力、设备控制和状态。状态 −1 至 −5 依次为读取失败、时钟或复位条件未满足、采样变化、核心或能力值异常、角色或软复位不符。1 表示未确认停机，2 表示已停机。末尾 `cap` 为 GHWPARAMS3，端点数含 EP0。状态 2 也不能单独证明可接管。

**菜单和状态字段**

- `wifi=1 nx-rails=1` 读取命令数据库及 TCS0。第七行 `rails st=2` 只表明元数据齐全且 TCS0 当时空闲。三组完整掩码为 `3f 3f 7`。负数依次区分映射或分配失败、资源不完整、控制器忙或不支持。
- 新内核第八行 `gcc` 按 [SM8550 GCC](https://github.com/gregkh/linux/blob/v6.18.66/drivers/clk/qcom/gcc-sm8550.c) 的 CFG_GDSCR 完成位解码 PCIe0 和 USB 控制器及各自 PHY。0 未完成，1 下电完成，2 上电完成，3 冲突，−1 未测。时钟状态不能证明枚举成功。
- 第 2 项 `macOS - NX729J Kiwi` 额外设置 `nx-kiwi=1` 并关闭 ADSP，避免同时读取 modem。只在内存中加载校验 AMSS 候选文件，随后释放缓冲区。第八行 `amss=6008896` 表示文件校验通过，0 表示未读取或尚未完成，负数为 errno 的相反数。此菜单不触发上电、DMA 或射频。第 1、3 项保持无线关闭。
- `macOS - NX729J SPMI` 的 `nx-kiwi=2` 保留以上检查。可直接运行 `sysctl kern.rm8`。新增第九行 `spmi`，`st=2` 为全部候选页完成，`1` 为正在读取，`-1` 为映射失败，`-2` 为仲裁器布局不匹配，`-3` 为超时，`-4` 为部分失败。`ok/fail` 是有效和失败的掩码。`en/reg` 是前八页 0x46 和 0x08 的第 7 位。`sel` 按小端列出原始 0x40 和 0x41，`clk` 为 GPIO3 的使能及引脚配置。引脚配置无法确定时钟是否振荡。可用 `python scripts/nx729j-status.py` 离线解码这九行或旧格式报告。

`--pe-nx-wcn` 的第 2 项固定使用 `wifi=1`。探测范围由内核决定，重打包旧内核不会改变其行为。

- 旧图形内核沿用平板路径，向 IORegistry 发布本地地址，读取 GCC 和 TLMM，电源域与时钟满足条件时还会读取 PCIe 根端口。此时 `[wifi] st=3` 的 `id` 属于根端口，不能用来判断无线芯片型号。
- e207848 的 macOS 构建为 [WifiProbe](../package/WifiProbe.cpp) 启用 `NX729J_WCN=1`。`wifi=0` 不启动探测。`wifi=1` 仅以只读方式映射 GCC 和 TLMM，不发布地址，不上电、不复位，也不映射 PCIe 根端口。采样成功止于 `[wifi] st=2`，后续根端口字段为零。这里的 `st=2` 是进度值，启动参数仍是 `wifi=1`。

[引脚采样](../package/NxWcnSnapshot.h)保留 PE `--wcn` 原有的 GPIO80、82、94 三个字段。GPIO82 是蓝牙 SW_CTRL，WLAN SW_CTRL 是 GPIO83。需要区分两者时查看内核消息中两行 `NXWCN cfg/io`，分别记录 GPIO80 至 83 和 PCIe 的 PERST#、CLKREQ#、WAKE#（GPIO94 至 96）。每组斜线前为引脚配置低 10 位，后为输入和输出锁存值的低两位。单独读取 `--wcn` 不含这两行消息。

菜单不提供 `wifi=2` 或更高等级。旧路径会改动共享电源、时钟、总线和 DMA 配置。新版探测线程只接受 1 档，其他驱动仍可能单独处理更高档参数。[ShengEthernet](../package/ShengEthernet.cpp) 在无线驱动接入之前会丢弃帧，即使 `en0` 报告链路已启用，也不能据此判断已联网。

通过局域网登录需要 macOS 获得可达地址、用户开启「系统设置 → 通用 → 共享 → 远程登录」并授权本机账户。仅在受信任的局域网中使用。SSH 可以在线查看服务、IORegistry 和用户态日志。内核集成在启动镜像中，修改后仍需重启。Linux PE 只能读取已保存的上一轮记录。

Kiwi 和 SPMI 镜像的第 374 个附加文件是 [net](../scripts/nx729j-net.sh)，权限为 0444。51927889133 的 Kiwi 包占用末簇 1,200 字节，新增首次使用选项后占用 1,544 字节。此次包不更新旧 `rm8`。在受信任的局域网中，可在手机桌面执行 `sh /var/ngpu/net`，本地查看以太网类接口的私有 IPv4 地址、TCP 22 监听状态和 ED25519 主机指纹。脚本不打开远程登录，不请求密码。地址与指纹只在本机核对，无需上传。

首次打开远程登录时，系统可能尚未生成 ED25519 主机密钥。[Apple 的 sshd-keygen-wrapper](https://github.com/apple-oss-distributions/OpenSSH/blob/f386b2e948280f6ecac875329c0b56020821d558/sshd-keygen-wrapper.8) 会在收到连接时检查并生成主机密钥。若新版工具提示 `sh /var/ngpu/net init`，可在手机上手动运行一次。只有本机 22 端口已经监听回环地址，且未读到主机指纹时，工具才向本机 127.0.0.1 发起一次握手。它不尝试登录，丢弃握手时收到的密钥，只从本地公钥文件读取指纹。普通 `net` 不发起连接。

当以上条件满足时，手机会给出连接命令。在电脑的仓库根目录执行，把 USER 换为实际账户，地址和完整指纹以手机显示为准。工具只接受指定的单个内网 IPv4，核对指纹后使用临时 known_hosts 和系统 OpenSSH 交互登录。连接结束清除临时文件。不要通过聊天或命令行参数传递密码。

```sh
python scripts/nx729j-live.py --connect USER@LAN_IP --fingerprint SHA256:FULL_FINGERPRINT
```

已连接 Tailscale 时，也可以把 `LAN_IP` 换成手机在 Tailscale 中显示的单个 IPv4 地址。电脑端支持 `100.64.0.0/10`，不会自动搜索设备、回退到旧热点地址或放宽 ED25519 指纹校验。手机上的 `net` 仍只列出局域网地址，指纹应与原先相同。Tailscale 在线、发现包可达、IP 隧道可达和 22 端口可用是四个不同的状态。可在电脑依次用 `tailscale ping --tsmp IP` 和 SSH 握手检查后两项。无需打开 Tailscale SSH，继续使用 macOS 的远程登录服务。

#### USB 串口与 SSH

##### Linux v6.18 高速设备模式预检

Linux v6.18 的 [NX729J 最小设备树](https://github.com/torvalds/linux/blob/v6.18/arch/arm64/boot/dts/qcom/sm8550-nubia-nx729j-min.dts) 对 `usb_1` 删除 `usb-role-switch`，固定 `dr_mode = "peripheral"` 并设置 `maximum-speed = "high-speed"`，只保留 `usb_1_hsphy` 的 EUSB2 中继器。对应的 [DWC3 Qualcomm glue](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/dwc3/dwc3-qcom.c) 先准备时钟和 USB2 PHY，再由 DWC3 核心发布设备角色。这个证据支持先做只读预检，不能证明当前固件可以安全取得 DMA 或启动控制器。

源码新增 `nx-acm-preflight=1` 入口。它在显示交接后延迟 30 秒调用 `nxObserveUsb(false)`，只读 GCC、TCSR 和 DWC3 身份/空闲状态，禁止 SuperSpeed glue 读取、Apps-SMMU 租约、端点命令和 `DCTL.RUN_STOP` 写入。预检使用 `usbPreflightProfile`，要求 `wifi=0`、`nx-kiwi=0`、`usb=0`、`native-ufs-root=1` 和现有 Data 保留参数，并拒绝同时启用 `nx-acm`。菜单生成器可用 `--pe-nx-acm-preflight` 生成第 1 项 `macOS - USB HS preflight`，第 2 项保留文字控制台。报告仍通过 `sysctl kern.rm8` 的 `usb st=...` 行读取。

该模式不能枚举串口，也不会修改 USB 状态。只有预检确认 USB2 核心处于设备模式且停机，后续才适合单独评估 HS-only ACM。它不会替代当前 `macOS - USB serial` 实验项。

[51967209616](https://github.com/GZX0/nx729j-macos/actions/runs/51967209616) 已在 macOS 15 完成 XNU 编译，源码 [06628c3](https://github.com/GZX0/nx729j-macos/commit/06628c3a405cae3c9d2e04cc2242ddd69fde434b)。本地重打包通过解包比对。相对实测 Wire 版，仅内核、第二项菜单和 net 文件内容变化，保留原始固件、设备树、Data 种子、Adreno 740 固件和其余附加文件。镜像绑定当前安装，不应跨设备刷写。Windows 的 `--report` 来自 [b3d230e](https://github.com/GZX0/nx729j-macos/commit/b3d230eb2042d3efce4cad6328bf8bb556ec39b6)，可用于该镜像。后续无线采样 [593d7c3](https://github.com/GZX0/nx729j-macos/commit/593d7c32bd657f6648a804c1091299f5d7ef621c) 仅在主机及交叉编译环境中验证。分支共通过 190 项本地测试。

**实验入口为第 2 项 `macOS - USB serial`。** 请连接可信的 Windows 电脑，使用能传数据的 USB 线，开机前接好。第 1、3 项保留原有启动参数。保留系统卷、Data 和已安装账户，不初始化。该模式不启用无线、OTG 或 USB 网络。驱动失败可能卡住或黑屏，先保留可进桌面的 Wire 镜像。

1. 手机进入放大横屏桌面后保持解锁。Windows 应出现 `1209:0001` 且序列号为 `NX729JACM` 的 COM 口。可以用 `python -m serial.tools.list_ports -v` 在本机确认。不要把其他串口当作手机。
2. 电脑未识别时，手机终端执行 `sysctl kern.rm8`，看最后的 `port` 和 `acm` 行。无需 sudo。不要反复插拔，驱动在断线或枚举超时后停止，不会重新接管。
3. 若已有 COM 口，在开启远程登录的原账户（UID 501）执行 `sh /var/ngpu/net usb`。首次没有 ED25519 指纹时先执行 `sh /var/ngpu/net init`。保持该终端在前台，不要分享指纹画面或登录密码。此脚本依赖系统 Perl、Socket 和 Fcntl，只连接手机本机的 `127.0.0.1:22`。两次打开串口分别用于校验主机密钥和 SSH 登录。首次打开等待不超过 120 秒，超时后可在设备仍在线时重启脚本。
4. Windows 需要 OpenSSH 和 pyserial。按手机给出的格式在仓库根目录执行 `python scripts/nx729j-acm-ssh.py USER --port COM7 --fingerprint SHA256:...`。替换用户名、实际 COM 口及完整指纹。密码只在本机 OpenSSH 提示时输入。可加 `--report` 仅读取并解码 `kern.rm8`，完成后自动断开。重新连接需要在手机再运行转接命令。
5. 在电脑输入 `exit` 结束交互登录，在手机按 Ctrl-C 可停转接。脚本不会启动 SSH 服务。要停用远程登录请在 macOS 共享设置里关闭。

`acm st=2` 只说明内核线程已启动。还须分别确认 Windows 识别、前台账户取得设备节点、主机密钥匹配与 SSH 认证成功。`st=-1` 启动参数不符，`-2` 交接或映射失败，`-3` 受电或 PHY 未确认，`-4` 内存分配失败，`-5` 控制器启动被拒，`-6` 线程未创建。低于 -100 时，工作线程已停，错误码为 `-100 - st`。`port` 保存首次供电样本，不会在读取报告时再次触发总线操作。

专用模式通过 `nx-acm=1` 启动。保留 `usb=0` 以关闭平板 USB 路径，使用 `sheng-video=0` 排除视频引擎设置第二套一级翻译。早期 UFS 交接只借用映射地址，返回前封闭访问。[端口](../package/NxUsbPort.h)仅在原有时钟、设备角色及 5V 受电状态满足条件时修改 USB 会话位。两套 PHY 的通知次序参考高通设备模式，控制器只开放 USB2。不会写入 PMIC 电源或切换主机角色。SMMU 安全依赖固件已移交且无锁定的旧翻译项，这一条件无法仅靠读取通用寄存器证明。供电判据、DMA 一致性、USB 枚举和登录均需真机验证。

目标是 Windows 10 自带的 [Usbser.sys](https://learn.microsoft.com/windows-hardware/drivers/usbcon/usb-driver-installation-based-on-compatible-ids)。这条路线只需要普通数据线，不依赖 DHCP、USBMux 或 OTG。**Link 和 Wire 镜像均不启动串口，也不包含手机端转发程序。** 当前进展如下。

- [构建脚本](../scripts/nx729j-acm.py)校验[一加 DWC3 源码](https://github.com/yzddmr6/onepluspad-2pro-macos/tree/99d7077fe9ae0889d7c428395dc91a27b5b6fb83/drivers/soc/usb/Sm8750Dwc3)的五个可移植头文件、LICENSE 和 UPSTREAM。仅在新目录生成带许可的单端口副本，保留私测 VID/PID 1209:0001，使用固定通用串号 NX729JACM。不引入对方的电源、输入模拟、命令行或内存映射代码。复现时设置环境变量 `NX729J_ACM_SOURCE` 指向该版本的 Sm8750Dwc3 目录，执行 `python -B -m unittest discover -s tests -p 'test_nx729j_usb_serial.py'`。
- [专用页表](../package/NxUsbDma.h)参考 [SM8550 QUP](https://github.com/UniXNU/UniXNU-sm8550-common/blob/507be685956d29a7e0f256f44547b732618c5375/kits/Sm8550Platform/Sm8550QupDma.c#L10-L83)。仅在 RAM 中为 SID 0x40 准备从 IOVA 0x90000000 开始的 32 个 4 KiB 页。主机测试逐页遍历 32 位地址空间，确认只覆盖 128 KiB 数据区。[USB 流映射](../package/NxUsbStream.h)在模拟控制器中核验独占保留、拒绝已有或掩码重叠的 SID、在支持 ATOS 的模型中逐页检查翻译后才发布匹配，覆盖 47 个写入故障点。Wire 模型另行验证控制寄存器、36 个物理子页和全部 2048 个表项，覆盖 15 个写入故障点，不读写 AT 寄存器。[早期总线](../package/NxUsbBus.h)与[内核入口](../package/NxUsbStart.cpp)提供实际映射和缓存同步，硬件仍待验证。
- [串口控制器](../package/NxUsbSerial.h)与[缓冲区](../package/NxUsbAcm.h)在模型中测试了设备模式、重置、双向收发和 DTR 断开。上一连接有待处理传输时，先结束传输再接受新连接。没有向串口暴露终端或调试命令。
- [单口 ACM 资源检查](../package/NxUsbFifo.h)按 [Linux DWC3](https://github.com/torvalds/linux/blob/a79543c10b2022bbe6bc557a4c2f945f3b959e9e/drivers/usb/dwc3/gadget.c#L3312-L3396)和实测 64 位总线宽度，检查三个发送 FIFO 至少为 11、5、67 字，接收 FIFO 至少为 197 字。每字 8 字节。无论共用还是独立 RAM 都检查范围和重叠。离线解码器可以回放 Wire 报告。即便初次检查通过，软复位后仍需复核。
- [单次 USB 启动流程](../package/NxUsbOwner.h)在主机模型中串联了硬件检查、独立页表、SID 选择、映射和串口启动。启用前检查现有会话配置、设备角色、事件缓冲区和端点。共享锁仅用于映射及复核，不跨越 USB 复位。拔线、角色改变、错误或枚举超时均停止转发，不自动重新接管。已交叉编译 ARM64 模板。[XNU 轮询线程](../package/NxUsbWorker.h)仅在驱动启动后运行。Wire 内核不包含这条路径。
- [隔离检查](../package/NxSmmuIsolation.h)在新上下文启用前两次检查全部 70 个上下文，包含无路由的旧映射。未知的 VMID 0 活动映射会阻止接管。干净快照仍需配合平台独占与锁定项检查。[高速会话](../package/NxUsbSession.h)仅在显式选择、独立供电检测和高速通路确认后才可设置 HS 会话位。已在模型中模拟端口收发、断线后停机恢复和失去隔离时停止写入。没有在手机上设置这些位。
- 另有交叉编译过的 [C 转发器](../scripts/nx729j-acm-relay.c)，当前镜像用的是 net 脚本。[设备节点](../package/NxUsbNode.cpp)使用 `/dev/nx729j-acm`，限指定的前台用户独占打开，跟随 DTR 会话切换。设备节点的创建、锁屏撤销和 DTR 切换仅在模拟 XNU 接口下测试。[Windows 客户端](../scripts/nx729j-acm-ssh.py)限一个明确指定的 COM 口。串号只用来筛选，SSH 主机身份通过手机显示的 ED25519 指纹验证。已用真实 Windows OpenSSH、模拟串口、回环服务和临时测试密钥完成两次连接，覆盖主机指纹核对与登录。没有在红魔上完成 USB 枚举或 SSH 登录。

#### USB 直连 SSH

**手机当前仍为 `usb=0`，此功能尚不能在真机使用。** 手机端需要正常的 USB 设备模式、USBMux 枚举和远程登录。内核中有 AppleUSBXDCI 与 AppleUSBDeviceMux，尚未确认 macOS 设备端服务能发布 USBMux。平板 [QcomDwc3](https://github.com/UniXNU/QcomDwc3/blob/7c13943a757cd5e0234b51e13b159c858de6b57b/QcomDwc3.cpp#L256) 会操作 PS5169 对应的 GPIO7、28、29，红魔参考设备树在这条 I²C 总线上没有该芯片，不能直接启用。红魔 [Linux PE](nx729j-pe.md) 的 USB2 还需要 QMP 提供 PIPE 时钟。

842c627 起，macOS 构建先在输出目录生成 [NX729J 专用 QcomDwc3 源文件](../scripts/nx729j-dwc3.py)。核对锁定版摘要后移除平板的 PS5169、GPIO11 方向检测、主机角色切换和 DP 配置。保留 QMP，检查 PIPE 时钟、CFG_GDSCR 完成位和中继器的唯一 EE0 所有者，只允许 USB2 设备模式。该生成器不修改上游子模块。

已移除平板对 UFS 共用电源的直接请求及 2 至 64 GiB 的整段 DMA 映射。构建 51933186608 发现未实现的弱导入在静态内核中仍会导致链接失败。现在由设备入口显式传入资源申请函数，尚未接入硬件时使用空指针，手改启动参数也会在第一次硬件访问前停于 −18。下一步要落实共享供电控制和 SID 0x40 的受限映射，再验证中继器调校与 USBMux 配置。需要单独验证主机测试时，初始化锁定的 QcomDwc3 子模块，或把环境变量 `NX729J_DWC3` 指向同版 QcomDwc3.cpp。

待手机完成枚举后，Windows 上需运行 Apple Mobile Device 服务。只连接这一台 USBMux 设备。即使没有局域网，`sh /var/ngpu/net` 仍会先显示可用的 ED25519 指纹。在 Windows 的仓库目录执行以下命令，把占位符换成手机上的短用户名和完整指纹。

```sh
python scripts/nx729j-usb-ssh.py USER --fingerprint SHA256:FULL_FINGERPRINT
```

[直连工具](../scripts/nx729j-usb-ssh.py)通过 [USBMux 协议](https://github.com/libimobiledevice/libusbmuxd/blob/master/src/libusbmuxd.c)只查询本机 127.0.0.1 的 27015 端口。仅转发设备的 SSH 端口 22 到回环随机端口。只接受主机密钥核对和交互登录两次连接，每次重新核对 USB 设备。结束即关闭。工具不进行配对、不打开远程登录、不记录序列号或密码。已用模拟 USBMux 服务和真实 Windows OpenSSH 完成回环测试。Windows 本机的 Apple Mobile Device 服务也已成功响应 ListDevices，未发现 USB 设备。手机端出现 USB 连接命令仅表示 SSH 监听和主机指纹可用。

若已用其他工具将手机的 SSH 端口转到本机回环端口 2222，则改用以下命令，端口按实际转发填写。

```sh
python scripts/nx729j-live.py --connect USER@127.0.0.1 --via-usbmux 2222 --fingerprint SHA256:FULL_FINGERPRINT
```

#### 在线状态摘要

若已经在本机配置了可信主机密钥和密钥登录，可直接获取下列摘要。将 `redmagic` 换成已有的 SSH 配置别名或主机名。

```sh
python scripts/nx729j-live.py --ssh unixnu@redmagic
```

[状态工具](../scripts/nx729j-live.py)不配置网络和远程登录，不自动接受主机密钥。目标端使用 macOS 系统命令，无需安装 Python。只返回数字，不输出 IP、网络名、进程列表或注册表原文。

- `touch_mouse` 和 `touch_screen` 分别统计相对鼠标和直触设备。`hid_interface` 和 `hid_event_child` 统计其下的 HID 接口和常见事件服务。服务类名可能因系统版本变化，计数不能证明触摸已生效。
- `window_server`、`login_window`、`finder` 表示对应进程的数量，不能单独证明登录成功。
- `active` 为 en0 的链路标记。`ipv4`、`ipv6` 排除回环和链路本地地址，地址存在也不能证明可以访问互联网。

## Linux 菜单测试

运行 [package.yml](../.github/workflows/package.yml) 的 `menu` 目标，或按该作业的版本、目录和子模块清单准备四份 checkout。Ubuntu 24.04 使用 LLVM 18、mtools 和 dtc。这个目标只编译固件和打包诊断 FAT，无需 Apple 系统文件或平台标识。

```sh
export PATH="/usr/lib/llvm-18/bin:$PATH"
python3 device/scripts/build-nx729j-menu.py --core UniXNU --soc soc --uefi uefi-sheng --out out
python3 device/scripts/check-nx729j-boot.py out/nx729j-menu.img
```

[上游 ZTE 平台](https://github.com/UniXNU/uefi-sheng/tree/f8cd5789f33614fabee0901fbb512b050efbaa58/Platforms/ZTE/nx729jPkg) 原始 DSC/FDF 保持不变。另生成 UniXNU.dsc 和 UniXNU.fdf，沿用 ZTE 的显示、按键和内存驱动，加入 UniXNU、UniXNUDxe、UniXNURamDiskDxe 和 DarwinBoot。检查器解压实际 boot.img，核对 UniXNU 的四个组件及厂商 UFSDxe 这五个 FFS 文件的 GUID 和类型、设备树、分块头和 96 MiB 上限。运行时菜单中应出现来自 FAT 配置的 `NX729J RAM disk OK`，内置回退菜单不包含此项。

## 定位 UFS 交接冲突

如果内核显示 `NATIVE_UFS smmu: conflicting UFS stream mapping`，记录 slot、SMR 和 S2CR。主构建针对唯一的 slot 2、SMR 0x80000060、S2CR 2 处理队列停止后的固件交接。在保留原上下文的同时，沿用上游空闲上下文选择和写回检查。其他条件仍由上游规则处理。

保留红魔的厂商 UFSDxe。即使启动载荷全部驻留 RAM，厂商 PIL 在显示菜单前仍需要从分区读取固件。缺少该驱动时可能出现 `pil-abl Failed to read from partition`，随后在进入 UniXNU 之前停止。启动镜像检查器会拒绝缺少该组件的镜像。

## 12 GB / 256 GB 实机的 UFS 读取结果

在 [51297977621](https://github.com/GZX0/nx729j-macos/actions/runs/51297977621) 的内核上，保留 UFSDxe 并应用 SMMU 交接修复后，探针 11 显示 `manifest status=0 windows=3`。前两个窗口都返回 `read=1`。本次的 OS、SystemOS 和 App 是裸 APFS 容器，容器超级块在偏移 32 处有 `NXSB`，无需在偏移 512 处出现 GPT 签名。

探针 12 显示 `published=3 reads=397 failures=0 media=6`。屏幕上的三个系统卷 UUID 与 26C5035r 策略一致。Data 也有独立的卷 UUID。[ShengUfs](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/NativeUfs.cpp) 在报告末尾主动调用 panic。此次读取结果仅证明已发现卷，尚不能确认根卷挂载、Data 写入或 launchd 启动。

去掉探针后，原始启动配置和单核配置都在 DarwinBoot 交接画面之后黑屏。主机随后枚举到 `19D2:0112`。仅凭 USB 标识无法判断复位原因。单核配置已关闭 USB、UFS WriteBooster 和 UFS 一致性路径，仍复现问题。

以下工具仅接受上述构建的原始本地 boot.img，依赖 `uefi_firmware==1.17`。输出含有与本次安装配套的私有数据，请放在仓库外。它只修改 FAT 内的菜单，拒绝覆盖已有输出。

```sh
python scripts/nx729j-ufs-report.py ../boot.img ../ufs-report.img
python scripts/nx729j-ufs-report.py ../boot.img ../ufs-console.img --console
python scripts/check-nx729j-boot.py ../ufs-console.img
```

默认生成的报告菜单关闭 Data 持久化和日志写入。`--console` 的首项使用 [vc-text=1](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-verbose-text-console.patch) 显示内核日志，保留 GOP 和可写 Data，关闭平板的时钟、调频增强、温度探测、睡眠和启动载荷回收。另两项使用探针 13，在启动 UFS 后约 3 或 12 秒显示内存、进程数和读取计数并主动停止。这两项关闭 Data 持久化和日志，不能用于验证 Data 写入。菜单没有清除 Data 的选项。

[RamBlock](https://github.com/UniXNU/RamBlock/blob/847e7207056bd9d2b93543b43cc272fdf6ebf57d/NativeRamBlock.cpp) 对大于 2 GiB 的种子要求有效的读写存储才能写入。种子不匹配或存储为空时，普通启动不会自行初始化。[持久化窗口](https://github.com/UniXNU/RamBlock/blob/847e7207056bd9d2b93543b43cc272fdf6ebf57d/PersistOverlay.h) 包含一个头块和每页一位的位图。192 GiB Data 另占 1537 个 4 KiB 块，扣除所有保留区后剩余约 6.436 GiB。

## macOS 27.3 根卷挂载实测

文字控制台的普通启动项在上述 12 GB / 256 GB 真机上显示 `mount-complete volume Macintosh HD`，随后依次完成 SystemCryptex、Data、AppCryptex 挂载。设备号会随启动顺序变化，以卷 UUID 和挂载日志为准。`init (pid 1)` 发起挂载时仍可能在内核里准备用户空间，这一行不能单独证明 launchd 已执行。board.toml 的 macOS 配置已改用本次的 981 字节参数。

首次普通启动出现 `NativeRamBlock: the persistent store holds no Data of this seed (header 1)`。此值表示没有 SHNGDATA 魔数，随后 Data 写请求返回 `device is not ready`。在已备份的全新安装上单次确认初始化后，下一次普通启动未再出现上述错误。不要在日常启动时重复初始化。

本地脚本的其他模式仍然要求 51297977621 的原始 boot.img，各次独立打包，不能串接使用。

| 参数 | 菜单与适用范围 |
| --- | --- |
| `--install` | 第 1 项普通启动。第 2 项再次确认后才加 `data-reset=1`，会清除现有 macOS Data。仅用于已备份的全新安装。 |
| `--trace` | 开启进程启动和退出日志，分别使用 `data-fua=1` 和 `data-fua=0` 测试写入。两项均保留已有 Data。 |
| `--shim-only` | 保留进程日志和两种写入模式。将 FAT 中的 373 项附加包缩为原有的单个 APFS 启动工具，关闭 GPU 附加包挂载。此模式不清除已经写入 Data 的文件。 |
| `--snapshot` | 使用精简包，第 1 项在 UFS 启动后约 6 秒主动停机并显示内存、进程数及读取计数，第 2 项尝试多核启动。两项均使用可写 Data，主动停机存在中断写入的风险。 |
| `--timing` | 精简包与 SMP 模式。第 1 项让固件计时器保持原状，可能定时复位。第 2 项沿用已执行 launchd 的 `uefi-watchdog=1` 配置。没有自动重启或初始化参数。 |
| `--window` | 在已执行 launchd 的 SMP 参数后加 `memory-outside=0`，不接管 DarwinBoot 主内存窗口外的可用页。第 2 项额外关闭文字镜像和进程日志。 |

实机完整附加包在直接写入配置下最后可见 `App cryptex ... stage 5, status 0`，随后黑屏。日志中还有 `NativeLegacyDisplay: display object not attached (kext 0)`。这条消息来自 [IODisplay 对象附加流程](https://github.com/UniXNU/GopFramebuffer/blob/53f49cd506aa8e07adcfda22a620a2c70671e5b6/NativeLegacyDisplay.cpp)，不能据此判定黑屏原因。按上游 [App Cryptex 挂载顺序](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-app-cryptex.patch)，接下来会处理 GPU 附加包和 [APFS 启动工具](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-apfs-boot-shim.patch)。关闭 GPU 附加包挂载后，APFS 启动路径仍会导入附加包文件，因此单独测试精简包。

精简包实测最后新增 `owner Data: apfs_boot_util shim stage 5, status 0`，之后黑屏。没有观察到 `exec: pid 1 launchd`。保留原有信任缓存、内核、Data 种子和三个系统卷策略。仅在该构建的 FAT32 目录和两份分配表匹配时，才缩短附加包文件、回收尾部簇并同步 FSInfo。

## 从挂载到 launchd

第 1 项的单核定时测试在黑屏前未显示计数。第 2 项 `macOS APFS - SMP` 的实机录像明确显示 `exec: pid 1 launchd`、`Darwin Bootstrapper`、`FILESYSTEM CLEAN`、第一阶段 `apfs_boot_util` 退出状态 0，随后进入 `mount-phase-2` 并执行 `pid 7 mount`。这确认 macOS 进入用户空间。最后一行不能判断哪个调用导致黑屏。尚未验证 WindowServer、登录界面或桌面。

该结果使用精简附加包、直接写入、`smp=1 armcpu-spi-ipi=1 armcpu-self-ipi=1` 和进程日志。单核与 SMP 对照均保留可写 Data 和同一个 APFS 助手。不要将单核挂载配置或未经精简的完整构建当作已验证进入用户空间的版本。

后续 `--timing` 的第 1 项保留固件计时器原状。录像显示第二阶段 `apfs_boot_util` 退出状态 0，随后运行了 `usermanagerd` 和 `dirs_cleaner`（PID 14），两者退出状态均为 0。较早的 `applekeystored` 和 `BootCacheControl` 有非零退出状态，launchd 仍继续派发任务。尚未确认黑屏原因。两次 SMP 录像中，从绿色交接标记首次可见到黑屏分别约为 13.55 和 13.57 秒。交接标记早于实际跳入 XNU，录像时长不能代替内核时间。

复现同一构建的用户空间对照菜单时，使用配套种子并确保 Data 已初始化。第 2 项是已执行 launchd 的参照配置。保留第 1 项用于测试固件计时器，可能触发重启。只在本地打包并检查，不自动操作设备。

```sh
python scripts/nx729j-ufs-report.py ../boot.img ../ufs-timing.img --timing
python scripts/check-nx729j-boot.py ../ufs-timing.img
python tests/test_nx729j_ufs.py -v
```

`--window` 第 1 项最后可见 `exec: pid 29 prng_seedctl`，还观察到 `endpointsecurityd`、`tzinit`、`rootless-init` 和 `systemstats_boot`。从绿色交接标记到黑屏约 13.6 秒。第 2 项关闭文本和进程日志，约 12.1 秒后黑屏，未看到登录窗口。两项均保留同一 Data，不足以判断最后显示的进程或计时器是否导致黑屏。

## 已有安装的内核更新

本流程仅适用于原始构建 51297977621 的 192 GiB Data 安装。保留原始 boot.img、data.dbr、账户文件和本地解密身份。内核编译只需要该种子的 APFS Data 卷 UUID。不要把种子、账户文件或私钥放进仓库。

1. 用配套种子读取卷 UUID。下例从设备仓库目录执行，要求 Python 3.11+、uefi_firmware 1.17 和 GitHub CLI。请确保仓库内没有同名 Secret，以免覆盖。

   ```sh
   set -eo pipefail
   python3 -c 'import runpy,pathlib,sys; m=runpy.run_path("scripts/nx729j-ufs-report.py"); sys.stdout.write(m["seed_identity"](pathlib.Path("../data.dbr").read_bytes()))' | gh secret set NX729J_DATA_UUID
   ```

2. 在目标分支运行 package.yml 的 `kernel` 目标，recipient 填自己的 age 公钥。该目标跳过安装种子和系统卷生成，绑定现有卷标识，编译、预链接，并沿用上游的 panic screen 和完整性封装流程。确认绑定成功后可删除本次新建的临时 Secret。
3. 下载加密的 nx729j-kernel 产物。从构建日志的 `Staged kernel SHA256` 复制解密后内核的摘要到 `KERNEL_SHA256`。在本地操作，输出使用新文件名。

   ```sh
   set -eo pipefail
   age -d -i ../install.agekey kernel.zst.age | zstd -dc > ../nx729j.macho
   python3 scripts/nx729j-ufs-report.py ../boot.img ../ufs-watchdog.img \
     --watchdog ../nx729j.macho --kernel-sha256 "$KERNEL_SHA256"
   python3 scripts/check-nx729j-boot.py ../ufs-watchdog.img
   ```

重打包会校验原镜像和新内核摘要、Data 卷标识、内核格式和 UFS 交接标记，保留配套 Data、信任缓存、设备树和根卷策略。两个启动项都保留可写 Data，没有初始化或自动重启选项。第 2 项使用相同新内核和上次 SMP 主内存参数。第 1 项只增加 `nx-wdt=1`。

在第 1 项，SPMI 重启标记探测结果单独报告。即使该单元不可写，仍会查询继承的 Gunyah 计时器。STATUS 成功才发送 PING，准备成功后尝试每两秒服务一次。此路径不写 PMIC 重启标记，也不重新配置超时。前 24 次线程调用打印 `NXWDT t=... ping=... rc=...`。启动存储时 `NXMON` 会重报 probe 和 service 结果。service 为 0 表示服务线程创建成功，1、2、3 分别表示状态查询、初次 PING、线程创建失败。记录实际时间和返回值后再判断是否发生超时。

参考[同机型启动记录](https://github.com/2713385115/UniXNU-nx729j/blob/46add97d/docs/progress/BOOT-LEDGER.md)和[一加平板的菜单计时器服务](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/f28ed30f/firmware/boot-manager/UniXNULaunchDxe.c)。其他引导链的超时时间不能直接套用到当前手机。

## 多核中断和存储等待对照

[内核构建 51500608502](https://github.com/GZX0/nx729j-macos/actions/runs/51500608502) 的首项录像可见服务线程启动，前三次 PING 的返回值为 0，计时约为 0、2 和 4 秒。最后可见 `prng_seedctl`（PID 29）报告文件缺失并退出。约 6 秒后画面消失，未能辨认后续 PING。现有记录只能证明线程在启动初期工作，无法判定复位原因。

在上面的重打包命令末尾附加 `--irq`，可从同一个原始 boot.img 和诊断内核构造两个独立的对照项。两项均保留 SMP、`nx-wdt=1` 和 Data 直接写入，触摸仍关闭。为满足命令行长度限制，移除没有启用的可选触摸参数。

| 菜单项 | 相对看门狗测试的变化 |
| --- | --- |
| SMP - IRQ on CPU0 | [ArmCpu](https://github.com/UniXNU/ArmCpu/blob/13a27d44b1693cfe9073af6ab6264f8a307eccf7/ArmCpu.cpp) 的 `armcpu-spi-cpu=0` 将设备中断留在启动核心，保留核间中断。 |
| SMP - UFS paced | 恢复默认中断分配，使用 [ShengUfs](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/CompletionWait.h) 的 `native-ufs-wait=0` 在短轮询之间暂停。 |

两项均在进入用户空间后黑屏。第 1 项最后可见 `tzinit`，第 2 项最后可见 `systemstats_boot` 退出状态 0，且有 `NXWDT t=6004ms ping=4 rc=0 hz=19200000`。从绿色交接标记到黑屏分别约 13.7 秒和 15 秒。两项都没能确认黑屏的触发条件。

## 观察系统是否还在调度

使用带 `NXRUN` 的内核时，在本地重打包命令中用 `--progress` 代替 `--irq`。该选项会检查采样器标记并恢复默认设备中断分配和 UFS 等待方式。它从存储启动时开始采样，独立于看门狗服务线程，不启用 UFS 日志写入。

- `NXRUN` 约每 250 毫秒记录一次，最多 120 次。`ms` 从采样线程运行开始，`p` 为进程数，`free` 为空闲页数，`irq` 为 UFS 中断计数，`r` 为根卷读取计数，`w` 为持久化写入页计数，`err` 依次为根卷读取失败和持久化错误累计数。
- `NXWDT` 的计时起点是服务线程开始执行。记录每次 PING 前的 STATUS 结果和原始 x2 返回值，两条日志的绝对时间起点不同。屏幕不更新也可能源自控制台停止刷新。
- 第 2 项额外设置 `timebase-user=0`，通过内核读取时间。两项都保留 24 MHz 的系统时间基准。参见[上游用户态计时实现](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/timebase-user-scaled-read.patch)。

## 复现特定版本的内核诊断

以下命令在设备仓库目录中执行。`repack-nx729j-probe.py` 仅接受 Actions 构建 51215984371 的原始 boot.img 和 51238816005 的 nx729j-menu.img，检查输入摘要、BootShim、DTB 和修改过的分块，保留 FAT 文件长度。新构建的时间戳可能改变摘要。测试配置禁用持久存储参数并移除安装项。生成的镜像留在本地，勿提交到源码库。

```sh
python -m pip install uefi_firmware==1.17
python scripts/repack-nx729j-probe.py boot.img nx729j-menu.img ../nx729j-xnu-probe.img
python scripts/check-nx729j-boot.py ../nx729j-xnu-probe.img
```

可选的定时复位探针使用原始 kernel.macho 副本、[指定版本的上游诊断工具](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/scripts/patch-xnu-entry-probe.py) 和 NDK r27d 的 LLVM 工具。它在第一次平台初始化返回后等待约 7 秒再请求重启，不能用于正常开机。仅供临时内存启动，刷入 boot 会造成循环重启。

```sh
cp kernel.macho kernel-pe.macho
python ../UniXNU/scripts/patch-xnu-entry-probe.py kernel-pe.macho --reset-after _PE_init_platform --reset-delay 7
python scripts/repack-nx729j-probe.py boot.img nx729j-menu.img ../nx729j-pe-test.img --platform-test kernel-pe.macho
```

## macOS 27.3 全新安装构建

通用安装菜单使用 `wifi=0`。过去的 PCIe 实验参数会让带确认的启动参数超过 1000 字节。恢复后默认项为 981 字节，另加确认参数 ` data-reset=1` 共 994 字节。[安装检查](../scripts/nx729j-root.py)同时拒绝重复的无线开关和单独的无线供电参数。此处只影响全新安装，手动选择的 R5 联网项仍保持原配置。

在 GitHub Actions 里选择 `install` 同时构建启动包和系统卷。单独选择 `macos` 只构建启动包，选择 `root` 只构建系统卷。启动包需要仓库密钥 `UNIXNU_UNIQUE_CHIP_ID`，值为八位十六进制平台标识。三个目标都需要填入 `recipient`，只填写 age 公钥。在本地执行以下命令并妥善保存私钥，私钥和账户文件均应放在仓库外。

```sh
age-keygen -o ../install.agekey
age-keygen -y ../install.agekey
```

构建机为 `unixnu` 生成随机管理员密码，跳过设置助手，保留登录验证。每次构建启动包都会生成新 Data 卷 UUID。保留同一次构建的 boot、Data 种子和加密账户文件。已有安装升级时需要沿用原种子。

下载并解开 Actions 的两个 ZIP，进入空的私有目录。以下命令只解包和校验本地文件。先确认下载包摘要与 Actions 记录一致。账户文件解密后包含明文密码，避免将其打印到日志。

```sh
set -eo pipefail
age -d -i ../install.agekey boot.tar.zst.age | zstd -dc | tar -xf -
age -d -i ../install.agekey root.img.zst.age | zstd -dc > userdata-root.img
age -d -i ../install.agekey -o account.json UniXNU/account.json.age
python3 ../device/scripts/check-nx729j-boot.py boot/boot.img
python3 ../device/scripts/check-nx729j-storage.py --seed runtime/data.dbr
python3 ../device/scripts/nx729j-root.py --image userdata-root.img
```

[上游系统卷流程](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/docs/zh/guide/userdata.md)由 UniXNU 读取 Apple 恢复包中的原始磁盘。这里复用仓库内 26C5035r 的签名策略，按 4096 字节逐块生成三份哈希表。构建前后核对 OS、SystemOS、App 和各自的 .vroot 摘要。启动包检查还会从 FAT 提取配置和策略文件，核对三个签名头。系统卷校验会读完 17,603,493,888 字节镜像中的六个有效区域。写入 userdata 会破坏原有数据，且无法保证进入桌面。安装菜单中的 Initialize 会重新初始化 macOS Data，日常启动选择第一项。

检查器按 [UniXNU 布局](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/scripts/unixnu/userdata.py) 计算各卷、哈希表和对齐开销，按 [ShengUfs](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/NativeUfs.cpp) 预留日志区和 1024 个保护块。board.toml 中的 256 GB 布局使用 192 GiB Data。旧 210 GiB 种子不适用。更换大小会移动 Data 起点，不要用新尺寸覆盖已有安装。存储容量检查只覆盖配置和种子头，手机 GPT 由内核在启动时读取。

## 32 位 Windows fastboot 大镜像传输

部分 Windows platform-tools 在准备十几 GiB 的裸镜像时会报 `std::bad_alloc`。当主机无法自行分片时，可在本地把已验证的根镜像拆成标准 Android sparse 文件。以下命令只读写电脑文件，目标目录必须为新目录，额外需要约 17 GiB 空间。

```sh
python3 scripts/nx729j-root.py --image userdata-root.img
python3 scripts/split-nx729j-root.py userdata-root.img sparse
```

每片最多含 256 MiB 原始数据。前后 DONT_CARE 区间描述其他分片占用的位置。脚本按文件顺序独立解析分片，检查覆盖范围及原始数据，全部匹配后生成 `verified.json`。校验结果只说明传输文件可还原原始镜像。设备须支持 Android sparse 的跳过语义。实际传输必须保持同一目标、同一分区和分片顺序，中途不能擦除分区，不能把分片当作独立系统启动。

参考 [NX729J 的 iPadOS 移植记录](https://github.com/2713385115/UniXNU-nx729j/tree/main/docs/progress) 和[一加平板安装环境](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/main/docs/ARCHITECTURE.md)。一加方案的 SM8750 设备固件、独立 ESP 和 APFS 分区与本项目不同。
