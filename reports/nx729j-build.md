# NX729J 构建与诊断

## Linux 菜单测试

运行 [package.yml](../.github/workflows/package.yml) 的 `menu` 目标，或按该作业的版本、目录和子模块清单准备四份 checkout。Ubuntu 24.04 使用 LLVM 18、mtools 和 dtc。这个目标只编译固件和打包诊断 FAT，无需 Apple 系统文件或平台标识。

```sh
export PATH="/usr/lib/llvm-18/bin:$PATH"
python3 device/scripts/build-nx729j-menu.py --core UniXNU --soc soc --uefi uefi-sheng --out out
python3 device/scripts/check-nx729j-boot.py out/nx729j-menu.img
```

[上游 ZTE 平台](https://github.com/UniXNU/uefi-sheng/tree/f8cd5789f33614fabee0901fbb512b050efbaa58/Platforms/ZTE/nx729jPkg) 原始 DSC/FDF 保持不变。另生成 UniXNU.dsc 和 UniXNU.fdf，沿用 ZTE 的显示、按键和内存驱动，加入 UniXNU、UniXNUDxe、UniXNURamDiskDxe 和 DarwinBoot。检查器解压实际 boot.img，核对四个 FFS 文件的 GUID 和类型、设备树、分块头和 96 MiB 上限。运行时菜单中应出现来自 FAT 配置的 `NX729J RAM disk OK`，内置回退菜单不包含此项。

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

## macOS 存储布局

`macos` 作业构建启动文件。完整安装还需要[上游系统卷流程](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/docs/zh/guide/userdata.md)产生的 SHNGROOT v2 镜像。OS、SystemOS、App 及三个对应的 .vroot 表必须与 26C5035r 内核的策略匹配。boot.img、payload.img、data.dbr 都不能直接当作系统卷使用。

```sh
python3 scripts/check-nx729j-storage.py
python3 scripts/check-nx729j-storage.py --seed /path/to/data.dbr
```

检查器按 [UniXNU 布局](https://github.com/UniXNU/UniXNU/blob/0531d414fd04dcf60a3019e6e247547c8b33a326/scripts/unixnu/userdata.py) 计算各卷、哈希表和对齐开销，按 [ShengUfs](https://github.com/UniXNU/ShengUfs/blob/d9cdb02ce0f9a601224612cbbc791dc71c101801/NativeUfs.cpp) 预留日志区和 1024 个保护块。board.toml 中的 256 GB 布局使用 192 GiB Data。旧 210 GiB 种子不适用。更换大小会移动 Data 起点，不要用新尺寸覆盖已有安装。检查只覆盖配置和种子头，不读取手机 GPT 或验证系统卷内容。

参考 [NX729J 的 iPadOS 移植记录](https://github.com/2713385115/UniXNU-nx729j/tree/main/docs/progress) 和[一加平板安装环境](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/main/docs/ARCHITECTURE.md)。一加方案的 SM8750 设备固件、独立 ESP 和 APFS 分区与本项目不同。
