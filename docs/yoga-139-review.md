# Yoga 83ED · #139 显示接管与渲染复盘

[Stage 1 #139](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50727022426) 的配对构建为 `6bc125aba3c930ec668409947cf1b7c46fbf0fe0`，使用 26C5035r、UniXNU `6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4` 和 NativeMetal `24d15979cf470f90b312c2c5db42f41a80638e0b`。以下实机证据仅属于 #139。其后的工作区改动只做离线验证，Hardware: NOT RUN。

## 实机基线

快照序号 3508，CRC 有效，panic 标志为 0。最后一段有 84 条连续心跳，34 个有呈现活动的区间全部为 `gop_xr10_copy`，`cb4_zero_copy` 为 0。两张照片由机主提供，仓库不保存原图。

```text
fb_mdss=21/13/0/0  fb_gate=241172480  fb_intf5=8/0/0/0/0/0/0/0/0
fb_vig=0/0/0/0/0/0  fb_cb4=0/0/0/0/0/0  fb_src=1647534392/2
xr10_copies=1275  xr10_unstable=155  gpu_guard=1317/113/108/47/0
gpu_plugin=15/15/23  gpu_submit=6160/0/6169/0/1240
gpu_fence=3/6169/6169/6169/6162/0/0  gpu_hw=0/6167/0/0/0/0/0
gpu_recovery=0/0/0/0/0/0/0/0  gpu_selftest=11/0/9
ykb_tlmm=23262/0/0/0  ykb_irq=1/23262/59/0  ykb_down=39  ykb_up=39
```

`0x0e600000` 表示时钟通过，第一次时序错误为 Fingerprint。旧版在读帧行号之前就要求 TE、HS、VS 同时匹配。没有写计数器，也没有刷新 CTL。状态 8 与全零计数不能说明实际行号、帧号为零，无法从这份记录区分哪一项先失配。旧版行号越界返回 Unstable，和这次的首个错误不同。

## 逐层修正

| 路径 | 旧假设 | 现在的判断 |
| --- | --- | --- |
| INTF5 探测 | TE 配置位代表运行，HS 固定 1512 和 16，VS 固定 1512 × 2880 | 记录原始 TE、HS、VS 与 STATUS。DPU 9.2 读 +0x26c bit 0 判断运行。以 HS 高 16 位和 VS 推算总行数，保持计数器原值作为证据。 |
| DP3 采样、恢复和重绑 | 522540000 Hz、特定 eDP 版本、VPW、预取配置以及整套 60/90 Hz 空白时序模板 | 固件配置只要求真实的 INTF5 与 DP3 活动尺寸和纵向总行数自洽。比较两次实时采样及校准前后状态。无需读写 VPW 和预取参数。实测 60 Hz 通过才能授权导入。 |
| CTL0 | FETCH_PIPE_ACTIVE 整字等于 0x30000 | 只解码 X1E 的四个 VIG、六个 DMA 位和九个接口位。等待瞬态刷新完成，先检查独占路由再写使能。锁存、接管及恢复时复核所有权。 |
| VIG0/1 | 每半宽 1472，右管线只能取两种固定起点 | 保留固件的两段宽度及地址、X 裁切组合，逐行恰好覆盖 2944 像素。仅放宽不改变有效像素排列或取址的格式和操作位。旧私有队列仍要求两管线同基址。 |
| 部分提交和撤销 | 初始地址与格式可直接恢复 | 复核当前值属于启动、已知前帧或本次尝试，拒绝覆盖其他控制者。失去路由或映射确定性时保留可能仍被读取的页。 |

参考 [国光计数器与测频](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L7552-L7594)、[固件 VIG 快照](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L8129-L8138)、[Linux INTF](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_hw_intf.c#L305-L343)、[X1E 资源表](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_9_2_x1e80100.h#L306-L380) 和 [CTL](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_hw_ctl.c#L58-L69)。

保留的边界包括 MMIO 范围与访问故障、时钟和供电、固件 GOP 的 2944 × 1840 与 11776 字节步幅、真实帧号前进、无缩放且线性的像素布局、独占显示流和 CB4、4 KiB 页表、物理页完整性、TLB 同步、三帧同址验证与双管线确认。禁止因时间经过直接判定锁存。没有调整启动参数或切换刷新率。

## 渲染问题

本次为 6160 次用户态提交被接受，其中 WindowServer 1240 次。6169 是最后签发及硬件、软件均已完成的 fence 序号。没有记录 CP 错误或恢复时清除的 GPU SMMU 故障。上述计数无法保证片元颜色或混合结果正确。

- **顶栏黑胶囊**。照片中外形与 [同机型的空闲灵动岛记录](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/docs/zh-CN/install.md#L237-L239) 相符。[本机构建配置](https://github.com/ccmd16/UniXNU/blob/6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4/profiles/os/macos-27.3-26C5035r/profile.toml#L65-L71) 及 #139 配对 ADT 均为 Mac17,11、K114cAP。对方记录是 26C60，本机是 26C5035r。优先检查活动卡片是否会展开，保留机型与系统资源。
- **Search 条纹**。条带两侧对称、受侧栏边界限制，值得优先检查背景采样和模糊中间层。#139 未捕获该次绘制的纹理、采样器或 scissor。源图与最终输出还缺像素级对照。检索时上游默认分支与固定版本相同。[显式采样器](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L46304-L46316) 将 ClampToZero 和 ClampToBorderColor 都交给同一硬件边界色。按 [Metal ClampToZero 规则](https://developer.apple.com/documentation/metal/mtlsampleraddressmode/clamptozero)，只有至少一轴使用 Zero 且没有轴指定 Border 时才强制透明黑，缺失 alpha 的 R/RG 视图由通道映射补 1。主机可复现非默认边界色错误，其与实拍条纹的因果关系尚未确认。默认透明黑、混合轴、内联采样器、剪裁、混合和 b3a8 均保持原逻辑。
- [上游 WindowServer 的 Apple4 分支](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L39044-L39060) 与 [国光 v59](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage4-native-metal/patches/NativeMetal-x1e-v59.patch#L10406-L10423) 的默认能力报告不同。缺少实际 imageblock 调度证据，保留该策略。若直扫后条纹持续，单独比较聚焦与失焦、移动窗口和系统截图，再决定是否做背景模糊路径的单变量实验。

## 下一轮验收

用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 检查新序号。新增 `fb_timing` 按顺序记录 TE、HS、VS、显示起点、终点、DP 总量、DP 起点、有效尺寸、CTL 接口、取数掩码、有效位、拒绝原因、INTF_STATUS。有效位 1、2、4、8 分别标记前三项、显示和 DP、CTL、STATUS 已读。未采集项不能当作实测零值。原 `fb_intf5` 九项保持兼容。

目标为 `fb_intf5.phase=5` 且测频约 60000 mHz，`fb_vig.stage=4`，滑动窗口时 `cbFlips` 增加、无 FSR、恢复或新增 XR10 复制，连续区间出现 `cb4_zero_copy`。同一表面重提允许 `cb4_repeat`。同时对照键盘中断及按下释放、GPU 拒绝与完成前缀。若接管失败，保留 `fb_gate`、`fb_timing`、`fb_intf5`、`fb_vig`、`fb_cb4` 和 `fb_import`。

沿用 [主机离线环境](yoga-137-review.md#离线范围) 运行配对回归。扩展用例包括不同空白时序、使能配置和状态相反、超过 2880 行、短时忙 CTL、测得 90 Hz、路由或时序变更、非等宽 VIG 和 648 组真实 A7xx 采样器描述符对照。完整 Apple SDK 构建、实际面板锁存和图像结果另需验证。
