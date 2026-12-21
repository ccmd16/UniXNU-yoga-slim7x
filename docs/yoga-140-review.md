# Yoga 83ED · #140 显示与 Search 条纹复盘

[Stage 1 #140](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50740502100) 对应 `015debfdbed4883a439781f7a372ca2b712e6d01`。26C5035r 实机最新快照 seq 3585，CRC 通过，panic=0。31 个有呈现活动的区间全部为 GOP。以下新增实现仅在主机验证，Hardware: NOT RUN。

```text
fb_mdss=21/13/0/0 fb_gate=247463936 fb_intf5=9/0/0/283/77/1854/1946/90103/12
fb_timing=1/99090448/2903040/121000/2903039/125832144/4718664/120589184/0/0/11/0/1
fb_vig=0/0/0/0/0/0 fb_dp3=0/0/0/0/0 fb_cb4=0/0/0/0/0/0 fb_import=0/0
gpu_submit=7118/0/7127/0/1595 gpu_fence=3/7127/7127/7127/7120/0/0
gpu_hw=0/7125/0/0/0/0/0 gpu_recovery=0/0/0/0/0/0/0/0
```

## 固件寄存器与接管顺序

| fb_timing 字段 | 原值 | 判断 |
|---|---:|---|
| te | 1 | 配置使能 |
| hs | 99090448 | 周期 1512，脉宽 16 |
| vs | 2903040 | 1512 × 1920 |
| start | 121000 | 80 × 1512 + 40 |
| end | 2903039 | 周期末 |
| link_total | 125832144 | DP3 3024 × 1920，纵向一致 |
| link_start | 4718664 | 水平 72，垂直 72 |
| active | 120589184 | 2944 × 1840，与 GOP 一致 |
| ctl_intf | 0 | 未读 |
| ctl_fetch | 0 | 未读 |
| valid | 11 | 0xb 含 TE/HS/VS、显示与 DP、STATUS，缺 0x4 |
| issue | 0 | 未报告几何或访问错误 |
| status | 1 | 引擎运行 |

帧号前进 92，行号变化，动作位 12。EN 读零时已观察到帧沿，没有写 EN 或发 INTF 刷新。第一处拒绝为测频相对固定 60 Hz 目标超差。旧代码在之后还会再次检查 60 Hz，并用 16 ms 推算最大帧差。

新实现用同一授权期内的帧差和单调时钟测频。45–125 Hz 范围边界出现整帧量化歧义时才用有效行位置修正。观察 EN 的窗口为 24 ms。实测 90103 mHz 对应 35 ms 身份映射初检和 12 ms 看门定时器。必须读到至少三个帧沿，迟到回调按实际间隔核对。每次提交仍需 CTL 刷新完成、两个 VIG 回读正确、帧号推进且 CB4 归属未变。恢复也拒绝帧号重置。保留原有 CTL 独占、线性步幅与裁切、流选择、上下文、物理范围、页表和生产者校验。

启动参数 `vsync=60` 仅用于启动。通过身份映射检查后，同一工作循环更新现有软件定时器，按最近整数 Hz 重新发布刷新属性。记录 `fb_clk` 的 0x40 成功、0x80 失败历史，后续重新接管可重试。属性发布无法证明已连接的客户端重新取值或稳定输出 90 FPS。

## Search 横纹

机主确认 #140 仍有条纹。保留 ClampToZero 修正。[国光 v59](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage4-native-metal/patches/NativeMetal-x1e-v59.patch#L10410-L10422) 默认不报告 Apple4。[上游 24d15979](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L39044-L39060) 让 WindowServer 选择计算式背景捕获和模糊。关闭 Apple4 会同时改变路径纹理及多遍渲染。国光按剪裁框重叠省略部分屏障，上游按扩展区域判断重叠。未发现须改全局 scissor 或 RGB/alpha 混合的证据。

[Metal dispatchThreads](https://developer.apple.com/documentation/metal/mtlcomputecommandencoder/dispatchthreads(_:threadsperthreadgroup:)) 允许不满的最后一组。[片区写回](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/cpp/air-to-nir/src/air_imageblock.inc#L63-L103) 的范围可以大于活跃线程数。[并行化](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/cpp/air-to-nir/src/ir3_pipeline.cpp#L5602-L5627) 使用名义组大小步进。16 × 16 输出、16 × 8 线程组、尾组仅 6 行线程时，原算法漏写第 6、7、14、15 行，从 0 开始计数。

只在 X1-85 的并行片区写回中按各轴剩余线程数限制步长。整组、间接调度和全局线程坐标不变。AIR 缓存版本加 `-yib1`。用反射标志位 29 跟踪命中，不改变 ABI 大小或 PM4 配置。实际接触的 Search 绘制和片区范围未被捕获，仍需实机对照。

## 验收

用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 对照新快照。

1. 查 `fb_intf5.phase=5`、`fb_timing.valid=15`、CTL 的 INTF5 与双 VIG，以及 `fb_clk`。夹具的 32 和 196608 只是模拟输入。真实 #140 未到 CTL、VIG、SMMU。
2. 活动区间要求 `fb_vig.stage=4`、`cbFlips` 增长、无新增恢复、故障或 XR10 拷贝，汇总出现 `cb4_zero_copy`。同槽重复单列。
3. 聚焦和移开 Search，移动窗口、改变宽度，比较截图及实拍。记录 `gpu_plugin` 第二个掩码和解析后的 `adreno.plugin.window_server`。低四位仍为初始化，高位 0x10 为 Apple4，0x20 为成功编码 imageblock，0x40/0x80 为 X/Y 尾组比块小，0x100 为并行写回，0x200/0x400 为同一并行调度命中 X/Y 尾组，0x800 为其中 Y 尾组带 blur、Blur 或 backdrop 名称标记。各位均是进程级曾经发生的事件，不能证明某个控件命中。对照 GPU 提交、fence、错误和恢复。若只出现完整组且条纹持续，下一步单独对照 Apple4。

沿用 [主机回归](yoga-137-review.md#离线范围)。新增用例回放 #140 寄存器，按帧差和频率重建约 1.021054 秒间隔，CTL 和 SMMU 独立模拟。另测 45、75、125 Hz、超范围、晚回调、恢复时计数重置和 S2CR 失权。主机与 QEMU 执行补丁中提取的逐轴 NIR 构造表达式，124800 组中旧步进漏写 29634 组，修正后为 0。该模型不编译完整 Mesa 后端。完整 SDK 链接、实机锁存和画面均待验证。
