# Yoga 83ED · #142 实机复盘与下一版验收

[Stage 1 #142](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50786668162) 对应 `e38f3c18e72164b2341ecdbf756e70781a169754`。实机快照 3720 校验通过，panic=0，机主确认正常关机。下述修改的 Hardware: NOT RUN。

## 画面节拍

tick 105 仍在扫描，tick 106 已回交固件。前者记录了以下数据。

```text
fb_intf5=5/0/0/883/537/1851/1943/90175/12 fb_dp3=12/2615/89902/1198/7
fb_cb4=3/1946/0/0/0/0 fb_repeat=91 fb_clk=90/112 fb_vsync=0 fb_late=0
fb_valid=2037 fb_retired=2037 xr10_copies=0 gpu_guard=5160/0/885/292/0 gpu_move=0/885/0
gpu_plugin=4111/4111/23 gpu_submit=7728/0/7737/0/2041 gpu_fence=3/7737/7737/7737/7730/0/0
gpu_hw=0/7735/0/0/0/0/0 gpu_recovery=0/0/0/0/0/0/0/0
```

根据 `tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin`，37 段出现新翻帧，1 段只有同槽重复，1 段回交。按相邻可比心跳统计，最高 135 帧 / 2.009695 秒，即 67.174 FPS。tick 91 到 95 的 8.032664 秒内面板计数增加 725，验证请求和新翻帧均增加 457，重复帧增量为零，实际约 56.89 FPS。窗口未标注具体操作，不作为拖动基准。[国光基准](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/docs/zh-CN/benchmarks.md) 的 90.02 FPS 统计 CADisplayLink 回调。

1. `fb_clk` 标志 0x70 说明定时器已配置、属性被查询且校准后发布成功。未观测到 VSync 客户端。原始启动参数 60 Hz 跳过注册前发布，后续发布无法证明已连接客户端重读了属性。现在注册前即用 90 Hz，按[国光固定间隔](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L10413-L10432)统一最短和最长周期。INTF5 校准仍能修正启动值。保留原系统定时器和面板模式。
2. 每次新提交使用唯一序号。确认帧计数推进、CTL 清空、两管地址与转换归属正确后，记录首次观测时间。仅在同一有效队头、同一固定内存、相同格式、写入者与复位代次均符合时直接完成一次。其余情况重新核对。避免为已经锁存的帧再次导入和遍历 SMMU。500 µs 定时器负责观察，时间戳包含观察延迟。未接管新的硬件中断。
3. #142 只有 GX 300 MHz 和 GMU 220 MHz 的非零表项，没有国光的动态调频策略。依据 [Linux GPU 配置](https://github.com/torvalds/linux/blob/v6.18/drivers/gpu/drm/msm/adreno/a6xx_catalog.c#L1474-L1507)和[带宽算法](https://github.com/torvalds/linux/blob/v6.18/drivers/gpu/drm/msm/adreno/a6xx_gmu.c#L1332-L1366)修正 SH0、MC0 的宽度、X/Y 投票、VCD 提交和 ACV 阈值。缺少有效元数据时保留旧表。保留原频率和热管理策略。

## Search 横纹

#141 和 #142 的 WindowServer 分别上报和屏蔽 Apple4，后者未编码 imageblock，横纹均可见。暂保留[国光 v59 的能力选择](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage4-native-metal/patches/NativeMetal-x1e-v59.patch#L10406-L10423)，限制在 X1-85 的 WindowServer。

- 对照 [v59 单采样分流](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage4-native-metal/patches/NativeMetal-x1e-v59.patch#L6379-L6390)，在记录 GMEM 临时指令前让有后备存储的合格单层 1× pass 直接走 SYSMEM，包括裁剪与 framebuffer fetch。保留光栅顺序、显式 GMEM、无后备存储、多层和多重采样限制。9 例与显式 SYSMEM 的 PM4 字逐项一致，63 个对照与 #142 一致。
- [NativeMetal 24d15979](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L46290-L46297) 对动态 cubic 退到最近邻，同值内联 AIR 走线性。仅修正 X1-85 WindowServer 非各向异性动态 min/mag 轴的近似，5 个组合与内联一致，58 个对照不变。未实现真正的三次滤波。
- v59 的 scissor 差异涉及全屏快速链及消除不重叠屏障，IR3 含 SSBO 读取和循环优化。未找到能将特定控件映射到视口、混合、半精度或某个 shader 的证据。保留当前屏障和编译器。24d15979 已限制缓冲区纹理元素数量。动态采样描述符和 PM4 分流都发生在着色器编译之外，沿用 #142 的 `-yib2` 键。#142 无缓存读写遥测，无法追认是否冷编译。CI 的构建缓存与目标系统的 AIR 缓存分开。

## 实机核对

在相同窗口大小连续拖动 15 秒，停下后聚焦和取消聚焦 Search，比较系统截图与面板。检查 TLMM 中断增量及回退，CB4 应持续翻帧且无故障、无 CPU 拷贝。用 `segment.cb4_active_intervals` 对比验证请求速率与实际新帧率。单段空值表示证据不足。

| 原始字段 | 口径 |
| --- | --- |
| fb_cb_us | 锁存样本数、提交总微秒、提交至观察锁存总微秒、最近等待微秒、直接完成次数。提交从 presentCB 开始，GPU 前置等待另计。 |
| gpu_power | HFI 确认的 GX kHz 和峰值 kB/s、CP 周期低字、采样微秒低字。有效区间差分含空闲和门控，不能直接代替 PLL 频率。 |
| gpu_plugin 第二个掩码 | 从 1 编号，14 主缓存命中，15 其他缓存命中，16 冷编译成功，17 写入成功，18 写入失败，19 无主目录，20 动态 cubic 线性近似，21 GMEM，22 SYSMEM。后两项在第 16、64 和每 256 次提交时检查成功编码的累计计数。进程命中无法确认 Search 单个绘制调用。 |

离线复现使用 `tests/yoga-driver-review.py` 的四组测试、`tests/yoga-metal-heap.py --frontend-only`、`tests/yoga-worker.py` 与 `tests/yoga-native-io-summary.py`。宿主和改版的上游 test_submit 夹具均保留 644 项分配共 2,621,832 字节，不能据此宣称无泄漏。
