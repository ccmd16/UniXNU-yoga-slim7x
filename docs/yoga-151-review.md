# Yoga 83ED · #151 实机与 #152 验收

[构建 #151](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50972811196) 的实机快照序号为 4055，CRC 有效，panic 为 0。机主确认亮度、电池和关机正常。下列新代码的实机状态为 **Hardware: NOT RUN**。

## 已观察到的故障和修复范围

- 无线。五份固件就绪，MSI 98 次，主接口曾就绪，控制客户端曾连接。扫描完成数为 0。主机复现了主接口注册前上电返回 -19，之后显示 IDLE 但扫描返回 -100。成功重试后历史错误仍可保留。现在先等主接口和频道，再确认上电和 INFO，按当前客户端和扫描代数确认完成。手动关闭后停止重试。蓝牙原始值 4/16/517/0/0/0 表示 UART 初始化忙。新增 QUP 版本与 RX 接管检查。未确认具体忙因，遇到外部路由、活动 DMA 或不明确的所有权仍拒绝接管。
- 键盘。真实中断 3243 次，无回退，按下和松开各 67 次。读取回调前后两个独立峰值为 6092 和 5359 微秒。保留 IRQ 和短脉冲复查，分别累计 IRQ 与计时器发布、有帧轮询、HID 派发和空唤醒后关联耗时。实际按下或滚动会临时提高 CPU 和 GPU 的目标档位，70 毫秒后按键提示减弱，155 毫秒后失效。触控板提示分别为 60 和 110 毫秒。调频保留原有温控、分档和故障保护。
- 图形。Search、Quit、Continue 两侧有横带，圆角出现不均匀黑边。窗口服务器标记 2199567 未显示第 24 至 26 项。对照 [国光的固定基线](https://github.com/UniXNU/NativeMetal/blob/f884d7ea60213e366d6b3da4d3427ac151b41ad2/cpp/air-to-nir/src/air_to_nir.cpp#L4998-L5017) 和 [v59](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage4-native-metal/patches/NativeMetal-x1e-v59.patch)，仅对 X1-85 片元着色器恢复精细导数，停用该项跨通道差分替换。缓存后缀 yib4。保持原采样器、混合、BLIT 和 90 Hz 扫描输出配置。

## 同一轮复测

1. 先连接 Wi-Fi，再关闭、重开、重新扫描并测试访问。检查 wlan_ctl 的上电、INFO、请求、完成及 BSS 数。wlan 首项 6 表示匹配完成，7 表示已连接。测试蓝牙扫描与配对，检查 bt_uart 拒绝项、bt 阶段 9 与 TTY 打开数。
2. 快速输入、删除和切换 Caps Lock，录制手指与字符。再滚动 15 秒并静置。比较 ykb_work、ui_us、cpu_opp、gpu_opp、fb_irq、fb_cb4 和 gpu_recovery。ui_us 只把按键发布和其后首次窗口服务器提交、新锁存按时间关联，超过 500 毫秒丢弃。窗口服务器可能提交无关帧，日志无法证明字符何时可见。
3. 相同缩放和背景下对比搜索框、胶囊按钮、窗口圆角、小组件及顶栏背景。忽略灵动岛。gpu_plugin 的 WindowServer 位从 1 起算，27 为精细导数，28 和 29 为透明和不透明边界，30 为内联 mip LOD 限制，31 为预乘 alpha 覆盖混合。命中证明管线发布，不能归因到具体像素。
4. 复查亮度、键盘、触控板、图标、电量与正常关机。用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 解读下一份 CRC 快照。
