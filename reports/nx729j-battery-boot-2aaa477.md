# NX729J 开机电量上报

适用版本为 2aaa477 的 ADSP online、GPU 横屏和两项菜单镜像。2026 年 12 月 31 日通过 SSH 安装，正常重启一次后已确认自动上报。无需更新 boot_a。上一次人工启动的记录见[带电 Hub 与 HDMI 实测](nx729j-online-2aaa477.md)。

## 真机验证

| 阶段 | 结果 |
| --- | --- |
| 首次安装 | 系统缺少 PrivilegedHelperTools，先创建 root 所有的父目录，再安装助手。任务发现原来已有电源对象，返回 `already-live`。 |
| 重启后未插线 | 新开机会话自动联网。系统任务执行一次，退出码 0，状态 `live`。ADSP 到达阶段 13，GLINK 和电量发布均为 3，UCSI 查询为 0 次。 |
| 电池供电 | macOS 只有一个 NxPowerSource。pmset 显示 81%、放电。电池电流 −695 mA，温度 33.5 °C。用户确认界面可见电量。 |
| 电脑直连 | macOS 切换到外接电源，显示正在充电。电池电流首次匹配值 +461 mA，电量从 81% 升至 85%。SSH 保持连接。 |
| 再次拔线 | 85% 时从 +502 mA 变为 −242 mA，第二次系统查询为 −247 mA。pmset 显示放电，供电来源恢复为电池。ADSP 仍为阶段 13，SSH 仍可用。 |

电流来自电池组，不能当作 USB 输入电流。IORegistry 的 Amperage 在放电时可按无符号整数输出，本次按 64 位有符号值解释，与 PMIC 微安读数换算一致。本轮尚未验证 Wi-Fi 未关联时启动、完全断电冷启动和多次重启。

## 系统启动时会发生什么

1. launchd 以 root 身份启动一次 [电量助手](../scripts/nx729j-battery-boot.sh)。它检查内核 UUID、版本、启动参数和分阶段接口。如果已有一份可用的 NxPowerSource 和电量读数，状态写为 `already-live`，不重启硬件。
2. 未启动时等待 en0 有效 IPv4、链路 active 和无线栈就绪，间隔 3 秒复核。等待期间每 10 秒只查本机状态。2aaa477 的无线驱动还会检查已关联接入点。开机未连 Wi-Fi 时不能显示电量。无需联网访问外部服务、启动 Tailscale 或插 USB 线。
3. 创建并同步 `in-flight` 目录后，按顺序申请 IPCC、PDC 父中断、引脚、SPI 和看门狗。每次写入前校验阶段，对引脚、SPI、使能和 ADSP 分别核对 PDC6。使用[已验证的启动脚本](../scripts/nx729j-adsp-online.sh)提交一次 adaptive 请求。
4. 校验装载回执、固件及对端就绪状态后启动 GLINK。收到完整的 PMIC 样本后再申请发布。内核按两轮有效采样注册电源。助手确认只有一个 NxPowerSource、pmset 报告百分比，才写入 `live` 并清除保护标记。这个过程需要等待采样，电量可能晚于桌面出现。
5. 同一轮不会重复提交硬件写入。进入硬件阶段后若失败、进程被打断或系统重启，标记会保留，之后的启动跳过硬件请求。保留现场排查，禁止在没有核对故障原因时清除标记。

助手不启动 UCSI、PAN、xHCI 或 DP，不调整 VBUS、电压、充电策略或网络。已有电池内核线程在助手结束后继续更新。新源码的 `kern.nxwcn_ready` 只用于下一版交接前的状态判断。交接后返回 0 属正常，不能用它判断电量上报是否中断。

## 验收与停用

系统任务为 `org.unixnu.nx729j.battery`。脚本和状态位于 `/Library/PrivilegedHelperTools/org.unixnu.nx729j.battery`，仅 root 可写。安装程序拒绝覆盖已有目录和启动项。使用独立的 `status.sh` 查询，或执行以下命令。

```sh
sudo launchctl print system/org.unixnu.nx729j.battery
sudo cat /Library/PrivilegedHelperTools/org.unixnu.nx729j.battery/status
sudo sysctl -n kern.nxbat_publish kern.nxbat
ioreg -r -c NxPowerSource -w0
pmset -g batt
```

在新的开机会话确认 `live`、发布状态 3、一个电源对象和真实百分比。再分别验证空口放电、接线供电和一次熄屏唤醒。已手动启动的会话中看到 `already-live` 只能证明没有重复启动。

停用使用安装包内的 `disable.sh`。它仅添加本任务的停用标记，保留现有电池线程直至关机。遇到尚未完成的硬件启动时不强制终止。更换内核后需要核对新构建的接口和版本，再决定是否重新部署。
