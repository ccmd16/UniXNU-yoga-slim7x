# Yoga 83ED · #143 实机记录与 #144 验收

[Stage 1 #143](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50797482959) 对应 `bd6880e8d0d3222206b99a670358ae469168d389`。快照 3797 的 CRC 校验通过。以下实机数据只属于 #143。#144 Hardware: NOT RUN。

## 关机与显示

运行期最后一条心跳 tick 140 的 `fb_cb4=3/3779/0/0/0/0`、`fb_repeat=78`、`fb_valid=3857`、`fb_retired=3857`、`xr10_copies=0`。tick 144 已回交一次，键盘中断停止，GPU fence 10737 全部追平。最后出现以下错误。

```text
[317307185us] Yoga first panic: Halt/Restart Timed Out @IOPlatformExpert.cpp:884
```

原始快照无法区分哪个关机回调卡住。保留 XNU 原有超时与 panic 路径，在平台入口、NVRAM、优先通知、并发驱动、等待 ACK、平台动作及最终 PM 等待前后记录单调时间。每条记录只在内存中一次性预留，不在回调里等待 USB。用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 查看 `shutdown.outstanding`。按阶段、类名、ID 和起始时间配对，优先看最内层未完成的调用。若最后记录是平台入口，需要继续定位实际断电流程。日志不完整不能单独定责。

## 性能

tick 93 到 103 的 20.080401 秒内，触控板输入增加 1996 帧，窗口验证增加 723，双 VIG 新锁存增加 724（36.06 FPS），721 次直接完成。平均提交 761 µs，观察到锁存平均等待 7804 µs。不是固定负载基准。八段可比较 CP 样本约 300 MHz。

- 在 [国光 c0d3d987 的 GMU](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-gpu/X1EAdrenoGmu.cpp) 和 [Linux X1E80100](https://github.com/torvalds/linux/blob/v6.18/arch/arm64/boot/dts/qcom/x1e80100.dtsi) 的基础上，按分档与 cmd-db 电压表裁剪频率、带宽档位。自检成功后独立线程按 10 ms 采样，目标负载 40%。八个温度通道必须有效，70/78/85 °C 分别限制到 800/550/300 MHz，5 °C 回差。缺失或过期温度请求 300 MHz。HFI 异常冻结升频，重试最低档，未确认前不能断言实际频率。
- INTF5 VSYNC 为 [MDP 位 23](https://github.com/torvalds/linux/blob/v6.18/drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_9_2_x1e80100.h#L352-L358)，MDSS SPI 83 对应 INTID 115。双边沿校准后唤醒显示工作循环，保留超时观察与原有帧推进、CTL、地址和生产者检查。重复帧不增加新锁存数。长间隔可能包含桌面静止。
- #143 命中 Apple4 屏蔽、冷编译、写入和 SYSMEM，未观测到动态 cubic。参考 [03937b39](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/03937b39a6d6dc87e368f472f90f05a03334e61e)，只在 X1-85 执行 CP_BLIT 的相关段结束前发布写入。对照 [ac205632](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/ac20563236e3690fe6c94d5476e30ab2417ec8e4) 后保留 24d15979 已有的参数表、AIR 和跨段恢复逻辑，以及当前 IOSurface 通知顺序。未改着色器生成或缓存键。五组旧路径命令顺序有差异，20 组新路径与 28 组对照通过。命令顺序不证明 Search 控件实际调用或视觉结果。

## 外设边界

- 左后 SS0 以 [X1EUsbXhci 的控制器表](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-usb/X1EUsbXhci.cpp#L61-L65) 为参考。只接管 0x0a600000 已停机、已供时钟的主机。检查 0x1420 固件直通，禁止修改共享 SMMU 或复用根盘环。独立 xHCI 队列、DMA、工作循环和 USB HID 实例面向直连 USB 2.0 Boot Mouse 3/1/2。先测移动和三键，再拔插。未实现 Hub、滚轮扩展、高级接收器或 Type-C 角色切换。左前 CDC 与右侧 SS2 不参与。
- 手动亮度通过 [DP3 AUX](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-display/X1EBacklight.h) 读能力、模式及真实位宽，仅写亮度并回读。保留面板模式，最低亮度约 1%，5 到 500 nits 是估算。待确认系统控件是否调用已绑定的属性入口。自动亮度需要独立环境光支持。
- [电池](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-display/X1EBattery.h) 仅读取 INFO 与 STATUS。已有 AP 客户端、内存归属冲突或无初始 VERSION 时不接管。无 DSP 重置、限充或充电策略变更。

| 新字段 | 验收重点 |
|---|---|
| gpu_dcvs | 标志、忙碌百分比、最高温度（0.1 °C）、上限和已确认峰值 kHz、变档数、错误数。bit 7 表示 ACK 未知，bit 8 表示禁止升频。 |
| fb_irq | 运行中状态 2，中断、杂散、唤醒、迟到、最大间隔 µs、IRQ 直接完成、看门定时器次数。关机时看 segment.last_running。 |
| fb_pace | 相邻新翻帧跨 1、2、3、4+ 个硬件周期的次数与最近提交微秒。 |
| gpu_plugin | WindowServer 位 22 对应 blit_published，表示至少一个命令段生成成功。 |
| ss0_mouse | 阶段、端口、速率、错误、接入、收到的报告、已发事件、断开次数。3 等待，5 已发布，7 退出。 |
| fb_bl | 2 就绪，当前值、最大值、回读成功次数、失败次数。 |
| batt | 8 才有有效电量百分比，电源位 0 为接电、位 1 为充电，其后为错误及发布次数。 |

后续 Wi-Fi、蓝牙、扬声器和麦克风单独验收。重新测试前检查 GPIO67 真实中断、触控板、CB4、GPU 错误和根盘状态。
