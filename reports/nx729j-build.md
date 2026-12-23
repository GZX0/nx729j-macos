# NX729J 构建与诊断

## Linux 菜单测试

运行 [package.yml](../.github/workflows/package.yml) 的 `menu` 目标，或按该作业的版本、目录和子模块清单准备四份 checkout。Ubuntu 24.04 使用 LLVM 18、mtools 和 dtc。这个目标只编译固件和打包诊断 FAT，无需 Apple 系统文件或平台标识。

```sh
export PATH="/usr/lib/llvm-18/bin:$PATH"
python3 device/scripts/build-nx729j-menu.py --core UniXNU --soc soc --uefi uefi-sheng --out out
python3 device/scripts/check-nx729j-boot.py out/nx729j-menu.img
```

[上游 ZTE 平台](https://github.com/UniXNU/uefi-sheng/tree/f8cd5789f33614fabee0901fbb512b050efbaa58/Platforms/ZTE/nx729jPkg) 原始 DSC/FDF 保持不变。另生成 UniXNU.dsc 和 UniXNU.fdf，沿用 ZTE 的显示、按键和内存驱动，加入 UniXNU、UniXNUDxe、UniXNURamDiskDxe 和 DarwinBoot。检查器解压实际 boot.img，核对四个 FFS 文件的 GUID 和类型、设备树、分块头和 96 MiB 上限。运行时菜单中应出现来自 FAT 配置的 `NX729J RAM disk OK`，内置回退菜单不包含此项。

## 定位 UFS 交接冲突

如果内核显示 `NATIVE_UFS smmu: conflicting UFS stream mapping`，记录 slot、SMR 和 S2CR。主构建针对唯一的 slot 2、SMR 0x80000060、S2CR 2 处理队列停止后的固件交接。在保留原上下文的同时，沿用上游空闲上下文选择和写回检查。其他条件仍由上游规则处理。

可单独运行 `menu-no-ufs` 作对照。此目标在临时 FDF 引用的 APRIORI 和 DXE 列表中省去厂商 UFSDxe，依靠 RAM 中的菜单、内核和启动文件。下面的工具将该固件与已经验证的正式启动包组合，检查 BootShim、DTB、FFS 文件清单和原始载荷。工具不会访问手机。镜像仍需要独立的匹配系统卷。

```sh
python3 scripts/swap-nx729j-uefi.py boot.img nx729j-menu.img boot-no-ufsdxe.img
python3 scripts/check-nx729j-boot.py boot-no-ufsdxe.img
```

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
