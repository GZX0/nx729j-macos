# NX729J 的 macOS USB 2 主机与系统键鼠

## 目标和证据

让 IOUSBHostFamily 枚举物理 Hub 和键鼠，再交给系统 HID 驱动。当前 fbbecf0
上只确认了手机作为数据主机、供电角色、方向、显示器通知和电池状态。
系统树中没有 USB 设备。这条路径尚未上机。板级仿真和目标文件检查不能证明
真机上的 ABI、设备树、端口路由、HID 匹配或输入事件正常。

- [主机传输](../package/NxHidNative.inc) 只从独占的板级 xHC 工作线程访问
  环和隔离 DMA。读取真实 Hub 中断位图、下游状态、设备、配置、HID 和报告描述符。
  地址来自 Address Device 的输出上下文。一个高速自供电 Hub，最多四个下游
  键鼠槽位，每个一到两个受支持的 boot HID 输入接口。复位在下游端口防抖后进行。
- [设备状态机](../package/NxNativeHost.h) 在配置前复核身份、供电、TT 与路由。
  隔离不支持的设备。禁止存储、任意控制写、外部供电切换和直接透传 DMA。
  不给原先关着的 Hub 下游口送电。系统路径不向专用 HID 通路重复发送输入。
- [适配器](../package/NxNativeController.cpp) 只在真实根设备核验成功后异步装载
  IOUSBHostFamily，核对类大小，再附加 NxNativeController 和 NxNativePort。
  编译时按 macOS 27.3 的 ABI 分别检查 385 和 343 个虚函数槽位。与相机共用
  ABI 声明和调用辅助函数，不发布虚拟相机或键鼠。每次开机只申请一次。
- [请求队列](../package/NxNativePipe.h) 最多 32 项。按端点顺序完成。工作循环内
  再核对代次、票号、设备和管道。拔线、取消、租期失效后废弃未交付的报告，
  未完成请求以错误结束。诊断只含长度、类型和计数，不打印按键或设备标识。
- xHC 运行中可能缓存出队游标。只接受本次队列实际发布过的位置和周期位。
  完成事件仍须匹配当前唯一未决 TD。系统若在设备构造过程中先建默认管道，
  只允许同一创建线程绑定已预留地址。构造完成前只允许读取设备描述符。
  构造失败、返回不同对象或路由已撤销时，清除临时绑定和排队请求。

## 后续真机验证

只在含新代码的内核上显式运行。保持亮屏和 Wi-Fi，先保存工作。接可靠的
5 V 自供电高速 Hub，只接测试键鼠，不接磁盘。使用同一套新脚本和内核。
在手机上由 root 管理的目录中放置 nx729j-host.sh、nx729j-hid-watch.inc
和以下对应脚本。选与接线相符的一条，不能逐项试跑。

| 接线和当前授权 | 命令 |
| --- | --- |
| 一线通，显示通知已过期，独立 USB 2 数据对可用 | `sh nx729j-display-hid.sh native-usb2` |
| 一线通，有效四通道 Pin C 或双通道 Pin D | `sh nx729j-display-hid.sh native-pin-c` 或 `native-pin-d` |
| 普通带电空坞加键鼠，先完成对应主机检查 | `sh nx729j-hid.sh native-hub` |

脚本从新鲜样本核对 USBIN、角色、方向和连接代次。不得以电池组电压、旧 PAN
或单次 4.75–5.25 V 读数替代两轮合格的输入电压。脚本完成审计后先绑定
`kern.nxhid_keep`，再请求同代 `kern.nxnative_start`。这些命令只申请独立
USB 2 主机。不会启动 DP 画面、USB 3、OTG 供电、PD 协商或外部端口开关。

## 判定和停机

- 读取 `sysctl kern.nxnative kern.nxhid_watch` 不续期。先确认相同 gen、phase=9、
  err=0、至少两轮续期、active≥2、input≥1，且 requests=completed+pending。
  脚本还要求 nx729j-physical-usb2 子树中出现控制器、端口、至少两个真实
  IOUSBHostDevice、接口和 HID 服务。只有看到对应键鼠事件与实际输入才能判通过。
- phase 1–2 表示申请与根设备交接，3–5 为类校验、装载和父服务，6–8 为控制器、
  电源状态和根口。10 为已关闭。route_err、route 和 speed 用来判断路由差异，
  unsupported 和 setup 只记录不支持的请求类型与命令。blocked、stale、lost 分别
  记录硬件侧的拦截、失效和丢失情况。不要按出现顺序猜设备地址。
- 观察失败会取消续期。手动停止可用 `sysctl -w kern.nxhid_keep=0`。确认已回收
  且 pending=0，再看主机停机记录。停机或释放失败时停止测试，保留计数，
  不在本次开机重启主机。不要把专用键鼠重插脚本用于此系统入口。
- 若工作循环连续四次拒绝进入，err=22，控制器已请求停机。保留未完成请求与
  对象引用至重启，避免绕过系统工作循环回调。此时不能宣称回收成功。

## 可重复检查

`test_nx729j_native_host.py` 驱动真实板级入口和 xHC 模型，覆盖两种上下文宽度、
正反插、普通 Hub、一线通、失去供电与撤销。板级组合共 42 组。
`test_nx729j_native_kit.py` 在模拟工作循环上驱动相同适配器，验证请求、
回调、取消、关闭和重新取回，并用生成的 ABI 声明与测试头交叉编译 Apple ARM64
目标文件。实际 arm64e 内核链接、真实工作循环时序和真机枚举仍需新镜像验证。
