# NX729J Linux PE 与 macOS 启动日志

Linux PE 在手机内存中运行。主机可通过 USB 查询 Linux 运行时间、在线 CPU 数量和日志区状态。XNU 与 Linux 分别启动，PE 只能读取上次写入存储的 XNU 消息。崩溃前尚未写入的消息无法恢复。

## 构建与验证

在此分支的 `package.yml` 中选择 `linux-pe`。该任务不需要 Apple 文件或账户信息。下载 `nx729j-linux-pe`，核对 Actions 记录中的摘要与本地文件。解压后在仓库根目录执行：

```sh
python scripts/check-nx729j-pe.py ../nx729j-linux-pe
```

脚本检查下载包中的摘要、Android v4 头、ARM64 引导代码、设备树和内核配置。摘要文件与镜像来自同一构建，需独立核对构建来源。内核、设备树与静态 PID 1 均包含在 `nx729j-pe.img`。保留手机原来的 vendor_boot 和 dtbo。准备好能回到 fastboot 的按键组合和已知可用的原版 boot 镜像，再切换当前槽的 boot。不要将 PE 写到 userdata、vendor_boot 或 dtbo。

## 从主机检查

主机需要 Python 和 pyserial。手机启动 PE 后运行：

```sh
python scripts/nx729j-pe.py --observe 40
```

仅连接 USB CDC ACM，VID:PID 为 `1d6b:0104`。协议只支持 `status`、`window`、`messages`、`fastboot`。没有网络服务、通用 shell 或分区刷写接口。固件和 Linux 启动时会初始化硬件，PE 用户空间只以只读方式打开唯一匹配的 userdata，且不挂载手机存储。

| 返回值 | 含义 |
| --- | --- |
| `userdata=matched` | 发现唯一同名分区且大小匹配 256 GB 版布局，尚未验证 APFS |
| `userdata=unavailable` | 分区未就绪、识别失败或大小不匹配 |
| `window zero` | 预留的最后 32 MiB 全为零 |
| `window nonzero` | 有非零内容但没有 SHLOG001 标志，不导出内容 |
| `window unreadable` | 读取失败，不能推断日志是否存在 |
| `window shlog` | 检测到标志，继续校验版本、绝对 LBA、块数和消息区后才解码 |

## 记录一次 macOS 启动

按[诊断内核重打包流程](nx729j-build.md)在带 NXRUN 的安装配套内核上，将 `--progress` 换成 `--pe-log`。第 1 项保留 `log=0`，第 2 项 **macOS - save log for PE** 使用 `log=1`。两项都沿用原来的 Data 卷和默认 1 GiB 保留区。没有初始化、自动启动或自动复位。第 2 项会写入预留日志区，可能覆盖上轮记录。只用于按本仓库布局安装的 256 GB 机型。

测试后回到 fastboot，将同一槽的 boot 切换为已验证的 PE。日志应保存在仓库以外的私有目录中。下面的命令只创建新文件，成功读取后请求进入 bootloader。确认 fastboot 已重新枚举后再恢复配套 macOS boot。

```sh
python scripts/nx729j-pe.py --out ../private-msgbuf.txt --fastboot
```

PE 仅读取固定格式的 4 KiB 头和 128 KiB 消息区，不导出其余槽位和缓存。工具支持线性和环形消息。核对 boot ID、运行时长、轮次及错误计数，避免将残留日志误当作最新启动。若未找到日志，工具不会创建空文件。没有 USB 连接或复位未生效时，手动回到 fastboot。

## 参考

- [红魔 8 Pro 主线 Linux 的板级设备树和引导代码](https://github.com/KFCheems/nx729j-mainline-linux/tree/fcd37871e01c5fca37d1fb2859a54469647ed132)
- [一加 Pad 2 Pro 的独立安装环境](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/main/docs/ARCHITECTURE.md)
- [ShengUfs 日志预留区](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/NativeUfs.cpp)及[本仓库的 BootLog.c](../package/BootLog.c)
