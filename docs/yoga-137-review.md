# Yoga 83ED · #137 实机和下一轮验收

[Stage 1 #137](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50651726157) 对应 `be36337d72e426e2c53f96e7703a7471cfca43ef`。下列数据取自该次 CRC 有效快照 `seq=3423`。机主确认键盘恢复正常，未见闪白，macOS 顶栏仍有渲染异常。后续修改仅做离线验证。Hardware: NOT RUN。

## #137 的第一处显示失败

```text
fb_mdss=21/13/0/0  fb_gate=251658240  fb_dp3=0/0/0/0/0
fb_cb4=0/0/0/0/0/0  fb_valid=1506  fb_retired=1506  fb_faults=0
xr10_copies=1506  xr10_raw=1506  xr10_unstable=332  xr10_retry=53/279/0
gpu_guard=1414/424/230/102/0  gpu_move=0/230/0  gpu_sw=505/4/0
p0_pitch=11776  p0_elem=4  p0_bad=0  fb_wash=1505/0/0/0/0
ykb_tlmm=3967/0/0/0  ykb_irq=1/3967/32/0
```

时钟检查已通过。`fb_gate=0x0f000000` 中位 20 至 24 的值为 16，减一后解码为 `CountersOff`。资源层记录了 `NoCounter`，随后释放。CB4 与 VIG 均没有接管。40 个有显示活动的相邻区间均为 `gop_xr10_copy`。GPIO67 在工作期通过 TLMM 汇总中断唤醒，未发生轮询回退。停机状态要与工作期分开解读。

[原驱动](https://github.com/ccmd16/UniXNU-yoga-slim7x/blob/be36337d72e426e2c53f96e7703a7471cfca43ef/package/yoga-dpu/YogaMdssPlatform.h) 写入 3 后立即要求使能寄存器低两位回读为 3，绑定时采样器还会再查。快照只能证明某次检查失败。既没有写前写后的原始值，也没有当时的帧行读数，无法区分延迟生效、回读不反映活动状态和计数器确实停滞。

[国光 f3b09b64](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L7552-L7590) 检查行号变化，再以帧号测频。[Linux X1E80100](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_9_2_x1e80100.h#L338-L344) 将 DP3 接至 INTF5。[Linux 接口寄存器](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_hw_intf.c#L45-L47) 与板级偏移一致，MDP 起点为 `0xae01000`，INTF5 相对偏移为 `0x39000`，使能、帧、行分别位于 `+a8/+ac/+b0`。

## 接管和破图判断

- [计数器](../package/yoga-dpu/YogaIntf5Counters.h) 在工作循环上异步观察。已动的帧计数器无需重写。停滞且使能位不全时写 3 并执行屏障。如果持续停滞，仅在 CB4 配置授权、CTL0 空闲、指向 INTF5 与双 VIG、DP3 两端 60 Hz 时序匹配时，补一次 [INTF5 单接口刷新](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_hw_ctl.c#L134-L143)。这是针对寄存器可能延迟锁存的尝试，实机是否需要它仍待确认。全程不改时序、PHY、时钟和刷新率。
- 要求实际帧号前进及 1020 ms 窗口内实测约 60 Hz。保留固件的有效可编程预取，参考 [Linux 启用条件](https://codebrowser.dev/linux/linux/drivers/gpu/drm/msm/disp/dpu1/dpu_encoder_phys_vid.c.html#223)。接管后保留 DP3 观察者。检查 SMMUv2 的 4 KiB 能力、流路由和页表。先让原画面经 CB4 同址扫描至少三帧，再允许导入。两个 VIG 的右半屏可用源裁剪或同一行基址偏移表示。提交后重新取帧号，须有后续帧沿、刷新位清除和双管线匹配。无法证明安全时保留页表和内存引用。
- #137 的 332 次重试正好对应 230 次全局写入代次变化与 102 次查询不可用。全局代次也会因部分别名、写入清单不完整或跟踪表淘汰而变。目标表面的单独写入代次变化计数为零。重试次数不能换算成破图帧率。实时回调可能早于 GPU 完成，沿用 [原补丁](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/f22a67cb653c86ba1e45dcdea689a32fc0e01817) 的实时队列策略，显示路径继续核对硬件进度、软件完成及缓存处理后的前缀和写入代次。
- `b3a8` 的颜色平面采用 BGR10A2 UNORM，另有 A8。面板直扫使用不透明 XRGB10，`SRC_FORMAT=0x276ff`、`UNPACK_PATTERN=0x03020001`，保留固件 PCC。没有证据支持强制 XR 范围变换。旧快照缺少应用提交、恢复与 GPU 故障计数，也不能排除独立 CPU 写入或硬件缓存不一致。GOP 正在被扫描时 CPU 更新可能造成撕裂。顶栏问题是否还有渲染端原因，需要在连续直扫区间复测。

## 下一轮只需保存一次启动的有效快照

在桌面打开菜单、拖动重叠窗口、滚动，再停留几个心跳。对导出的快照运行 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin`。只把同一连续区间内相同显示代次的增量用于比较。

| 字段 | 判读 |
| --- | --- |
| `fb_intf5` | 阶段、使能前后值、两次行号、两次帧号、mHz、操作位。操作位 1/2/4/8 表示尝试使能、接口刷新、帧变化、行变化。阶段 5 通过测频，6 表示无进展，7 表示访问错误，8 表示模式或绑定失败，9 表示测频失败。 |
| `fb_vig`、`fb_src` | VIG 阶段、首个不符的偏移、期望、实际、格式、刷新位。4 为锁存，6/7/8 为布局、访问、超时。输入 FourCC 和平面数来自最近一次进入传输的表面，与输出分别记录。 |
| `fb_cb4`、`fb_import`、`fb_repeat` | 依次核对映射、锁存、恢复、FSR、原因与 FAR。另记可恢复的导入拒绝数与上次原因、同槽重提数。`cb4_zero_copy` 要求锁存增加，无错误、恢复及 XR10 拷贝增量。`cb4_repeat` 不增加锁存次数。 |
| `gpu_reg`、`gpu_addon`、`gpu_selftest` | 分别检查发布与注册、GPUBundles 安装、内核自测。任一项单独成功均无法确认桌面 GPU 加速。 |
| `gpu_plugin`、`gpu_client`、`gpu_submit` | 插件在初始化入口、状态创建前后和返回设备时上报标记。区分 WindowServer 与全部客户端，再看挂载、等待和提交。成功提交不等于完成。 |
| `gpu_fence`、`gpu_hw`、`gpu_recovery` | 分开记录有效位、已发出、硬件完成、软件退休、累计作业、恢复及故障代次。CP 错误 IRQ 与恢复期间清除的 GPU SMMU 故障独立计数，后者无法覆盖所有瞬时故障。累计完成含内核作业。 |
| `segment` | 统计最后一段连续心跳中每种活动的区间数。锁繁忙时当前提交组为空，单列上次完整 GPU 样本和时间。日志缺口、重启及截断都会切段。 |

若已连续直扫且顶栏异常仍出现，GOP CPU 拷贝不足以解释全部现象。结合对应时段的 WindowServer 提交、完成前缀、故障代次及输入输出格式继续定位。即使全部故障计数为零，也不能证明面板颜色正确。

## 离线范围

在 [原有固定源码环境](yoga-native-drivers.md#离线复现) 中运行以下命令。使用的基线为 #137，须叠加本轮工作区修改。显示寄存器、SMMU、设备端点和日志介质由模拟器提供。独立 Windows 模型还使用了 f3b09b64 的时序和颜色头文件。

```sh
python3 -B tests/yoga-driver-review.py "$core" "$S" "$U" "$G" "$n" \
  --kits "$ref/metal/gpu-review-kits" \
  --owned-armcpu "$ref/gpio-gic/yoga-qup0-irq-lease.cpp" \
  --arm-vm-init "$ref/mdss-reservation/xnu/osfmk/arm64/arm_vm_init.c"
```

原版和修改版 Adreno 提交测试均保留 644 处、2,621,832 字节分配，泄漏检查仍有已知问题。完整 Apple SDK 编译、链接、配对包加载和设备表现另需验证。
