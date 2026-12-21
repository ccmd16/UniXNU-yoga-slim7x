# Yoga 83ED · #144 实机与 #145 验收

[Stage 1 #144](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50838023944) 对应 `40897545bb38ebd5b252077b2a15adf2779f5c9a`。快照 `seq=3889 panic=1`。机主反馈拖动改善、键盘可用，图标缺失，Search 横纹仍在，鼠标需要通过扩展坞接入。未试亮度和电池。只公布必要的数值，不提交原始日志。#145 Hardware: NOT RUN。

## 已知与未知

```text
gpu_hw=0/8700/0/0/0/0/0 gpu_recovery=0/0/0/0/0/0/0/0
gpu_submit=8693/0/8702/0/5001 gpu_fence=3/8702/8702/8702/8695/0/0
gpu_dcvs=23/0/0/300000/800000/2/0
fb_irq=2/35982/0/35980/0/11151/3440/0 fb_cb4=3/4159/0/0/0/0
fb_repeat=156 xr10_copies=0 fb_bl=2/1024/2047/0/0
ss0_mouse=7/0/0/4/0/0/0/0 batt=9/0/0/13/0
Yoga halt: at=433385756 op=root target=PM id=1 begin=433374470 us=11286
Yoga halt: at=433385757 op=platform target=haltRestart id=1 begin=0 us=0
Yoga halt: at=463375478 op=timeout target=PE id=0 begin=0 us=0
[441811745us] Yoga first panic: Halt/Restart Timed Out @IOPlatformExpert.cpp:887
```

用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 查看运行期与末次心跳。硬件 IRQ 和 CB4 生效，关机阶段的回交不计为桌面拷贝。GPU fence 追平，未见 CP 错误或恢复，仍不能据此确认像素正确。800 MHz 是峰值 ACK，采样时均为 300 MHz，缺少 ThermalValid 和原始通道。SS0 错误 4 出现在首次 DMA 准入或启动前复查，尚未枚举。电池错误 13 也没有字段级证据。PM 根调用已返回，随后约 30 秒在平台阶段超时。按 [XNU 平台枚举](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/IOKit/IOPlatformExpert.h#L72-L84)，平台参数 1 请求重启。

## #145 验收

1. 同一桌面观察 Finder、Dock 和系统设置图标。仅撤回 #144 的 CP_BLIT/UCHE 段尾和标记 23。保留 #143 的着色器、Apple4、缓存和普通提交。离线比对 48 个完整 PM4 命令流，Search 横纹另案。
2. 连续拖动后静置。参照 [TSENS v2](https://github.com/torvalds/linux/blob/v6.18/drivers/thermal/qcom/tsens-v2.c) 和 [国光 GMU](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-gpu/X1EAdrenoGmu.cpp)，检查 `gpu_tm` 掩码 8160、有效样本增加、温度变化、负载下多次高于 300 MHz 的 `gpu_power` ACK、CP 频率以及空闲回落。保留温度冻结、限温和 HFI 故障保护。看 `fb_irq`、`fb_cb4` 增长且无 fault、无 GOP 拷贝，复测键盘、触控板、亮度。
3. 左后口接带 USB2 的扩展坞，插拔 Boot HID 鼠标，检查移动、按键释放和重新枚举。参照 [国光 USB](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-usb/X1EUsbXhci.cpp) 和 [Linux xHCI](https://github.com/torvalds/linux/blob/v6.18/drivers/usb/host/xhci.c)。`ss0_dma` 模式 1 沿用直通，模式 2 为精确 SID 0x1420 私有 256 KiB 映射，拒绝共享写入和 CB4。只重置 SS0。看 `ss0_hub` 的层级路由、TT 槽端口和 `ss0_mouse` 阶段 5、发布数增长。无通用存储或非 Boot HID 支持。
4. 比较接电和拔电后的菜单栏。检查 `batt` 阶段 8、发布次数、百分比和充电位。按 [PMIC Battery Manager](https://github.com/torvalds/linux/blob/v6.19/drivers/power/supply/qcom_battmgr.c) 校验容量与状态，分离可选遥测，不改充电策略。若失败保存 `braw` 前两项拒收原因、累计次数及后续量值。
5. 手动关机并观察是否真正断电。之后可单独验证重启。仅在无 PE 回调、平台返回 -1 的普通路径发送 PSCI。关机用 SYSTEM_OFF，重启用 SYSTEM_RESET。保留 30 秒保护。成功不返回，末尾 RAM 日志可能未落盘。若失败保留 `shutdown.marks`、`psci-return` 的 W0 和 panic。

### 离线复查

沿用 [上一轮固定依赖](yoga-143-review.md) 和 `tests/yoga-driver-review.py`，增加 `tests/yoga-halt-psci.py`、Hub/TT 与 SMMU 失败注入、长时日志和链接检查。主机与 QEMU 无法证明真实功耗、图标、扩展坞兼容性、电池读数和固件断电。
