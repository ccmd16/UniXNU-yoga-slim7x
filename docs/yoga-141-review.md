# Yoga 83ED · #141 实机复盘与验收

[Stage 1 #141](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50773704792) 对应 `195c446a174afd0328e4da417b71ba25f88d5136`。以下实机证据只属于该版。后续修改的 Hardware: NOT RUN。

## 快照 3658

CRC 有效，panic=1。最后一条心跳在 284033490 µs，关机或重启时超时。现有证据不足以归因于显示或 GPU，本轮未更改关机逻辑。

```text
[291735679us] Yoga first panic: Halt/Restart Timed Out @IOPlatformExpert.cpp:884
fb_mdss=21/14/0/0 fb_gate=234881024 fb_intf5=5/0/0/28/1743/1869/1960/89124/12
fb_timing=1/99090448/2903040/121000/2903039/125832144/4718664/120589184/32/196608/15/0/1
fb_vig=2/0/0/0/145407/0 fb_cb4=0/0/0/0/19/0 fb_import=0/0 fb_clk=60/16
gpu_plugin=319/319/24 gpu_submit=6689/0/6698/0/1005 gpu_fence=3/6698/6698/6698/6691/0/0
gpu_hw=0/6695/0/0/0/0/0 gpu_recovery=0/0/0/0/0/0/0/0
```

38 个有活动的区间均为 GOP。CTL0 接口为 0x20，取数为 0x30000。双管线已保存固件布局，尚未锁存 IOSurface。整帧测得 89124 mHz。加入首尾行差后，约为 89124 × (91 + 1715/1920) / 91 = 89999 mHz。保留原始帧差诊断，只在计数与光栅有效时用行位置修正软件节拍。固件模式不变。

## CB4

旧实现对六个 32 位读数逐字比较。失败码 19 没有记录具体寄存器。固定读值和未使用字段均可复现误拒，真实的地址或控制位写入失败也可能返回同一码。[国光 f3b09b64](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage1-kc/native-display/X1EGopDisplay.cpp#L8279-L8318) 保存同组寄存器，写入后只核对 TTBR0 低字和 TCR。这里保留高地址与归属验证，按 [Linux 的写入顺序](https://github.com/torvalds/linux/blob/master/drivers/iommu/arm/arm-smmu/arm-smmu.c#L590-L650) 在 M=0 时先设置 TCR2、TCR，再写入 TTBR0 和 MAIR0。

| 寄存器 | 扫描时比较掩码 | 依据 |
|---|---|---|
| SCTLR +0x00 | 0x4fdfd7f9 | 非安全 AArch64 长描述符，保留 M、故障使能、字节序等检查。AFE/TRE 按建议写 1，忽略两位回显、保留位和仅安全上下文适用的 NSCFG |
| TCR2 +0x10 | 0x00038f17 | 检查 SEP、AS、PASize、硬件更新控制。保留固件 AS 与 TBI，32 位 VIG 无 64 位标签 |
| TTBR0 +0x20 | 0xffffffe0 | 4 KiB、T0SZ=32 的 L1 表含四项，基址从 bit 5 开始。分配和写入仍按 4 KiB 对齐。其他固件几何恢复时保守核对至 bit 3 |
| TTBR0 +0x24 | 0x00ffffff 或 0xffffffff | 核对 PA[47:32] 和 AS 选择的 8 或 16 位 ASID |
| TCR +0x30 | 0x00c0ffbf | 核对 TTBR0 几何、缓存、共享、EPD0、A1、EPD1。为禁用的 TTBR1 写入合法 4 KiB TG1。若恢复时 EPD1=0，改用 0xffffffbf |
| MAIR0 +0x38 | 0x000000ff | 当前块与页仅引用 Attr0，要求 0x44。高三字节沿用原值 |

参见 [Arm IHI 0062D.c 表 2-9](https://kib.kiev.ua/x86docs/ARM/SMMU/IHI0062D_c_system_mmu_architecture_specification.pdf#page=81)、[SCTLR](https://kib.kiev.ua/x86docs/ARM/SMMU/IHI0062D_c_system_mmu_architecture_specification.pdf#page=316) 和 [TCR、TCR2、TTBR](https://kib.kiev.ua/x86docs/ARM/SMMU/IHI0062D_c_system_mmu_architecture_specification.pdf#page=333)。掩码仅供本机这一非安全上下文使用。恢复先判 M，再复核活动上下文。数据流失权、有效位失配、TLB 超时、故障或未确认锁存均不得释放可能仍被读取的页。

## Search 条纹

#141 的 WindowServer 掩码 0x13f 含 Apple4、imageblock 和并行写回，未命中 X/Y 尾组。该观测以进程为单位，不能辨认单个控件。没有证据支持继续调整尾组算法。[国光 v59](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage4-native-metal/patches/NativeMetal-x1e-v59.patch#L10406-L10423) 默认不声明 Apple4。[上游 24d15979](https://github.com/UniXNU/NativeMetal/blob/24d15979cf470f90b312c2c5db42f41a80638e0b/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L39044-L39060) 根据 Apple4 选择背景捕获和模糊等路径。

仅在 macOS、芯片 0x43050c01、进程名严格等于 WindowServer 且原来会返回 YES 时改为 NO，选择多遍模糊。保留 Apple3、backboardd、其他应用与芯片、采样器、裁剪、混合、内存布局、提交和栅栏逻辑。AIR 缓存版本从 -yib1 更新到 -yib2。此项对照可能增加编码器和中间纹理开销。画面改善仍需实测，也无法单凭改善归因某条着色器指令。

## 下一轮

运行 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin`。检查新序号、panic、`fb_vig.stage=4`、`cbFlips` 增长、无新增 FSR、恢复或 XR10 拷贝以及 `cb4_zero_copy`。若仍失配，保留 `fb_cb_readback=offset/expected/actual/mask` 四个十进制值。偏移 0 表示 SCTLR，掩码 0 表示无记录。首个失配跨撤销保留。

核对 `gpu_plugin` 第二个掩码的 0x1000（apple4_suppressed）置位、0x10（apple4_reported）清零，再比较聚焦、失焦和移动窗口时 Search 两侧条纹。复核 fence、CP、恢复、键盘真实中断与关机结果。
