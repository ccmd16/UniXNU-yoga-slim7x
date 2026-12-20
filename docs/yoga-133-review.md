# Yoga 83ED · #133 实机复盘与后续验收

## 现场证据

对照版本为 [#133 第二次构建](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50519940099/attempts/2) 的 `cfa4afed9584eba47ae20ebfd7583297cc91acc1`。设备进入桌面，机主反馈触控板明显更稳，这次没看到闪白。键盘几乎无响应，菜单栏和窗口仍破图，拖动和滑动仍有卡顿。

用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 读取离线副本。CRC 校验通过，序号 3268，最后时间 267.981 秒，未置 panic 标记。保留 69 条完整周期记录。私人原始日志不随仓库发布。

| 证据 | 读数 | 解释 |
| --- | --- | --- |
| `ykb_state` / `ykb_frames` | 32 / 0 | 服务已启动，HID 层没收到键盘帧。触控板同期 6571 帧 |
| `ykb_irq` | 13 / 11 / 0 / 1 | 第 82 个 tick 时仍处于中断模式，下一条已退回轮询。Unrestored 会覆盖最初的退出原因 |
| `ykb_cancel_stage` | 1673 / 0 / 1798 | 共 3471 次读前取消，最后一项表示 RX 长度已写入，最后检查时 attention 消失。未知实机低脉冲宽度 |
| `fb_mdss` / `fb_flip` | 21 / 11 / 0 / 0，确认 0 | 资源已释放，最后拒绝项为 ClockOff。旧日志不能定位具体时钟分支，也未证明 DMA 已通过 |
| `xr10_raw` / `xr10_changed` | 2315 / 1973 | 使用固件扫描缓冲。173 次大面积写入合计 3747774272 字节。配置计时器频率不代表面板刷新率 |
| `xr10_unstable` | 417 | 293 次生产者代次或进度改变，124 次不可用。缺少全局代次与目标写入的分类 |
| `fb_wash` | 2144 / 0 / 0 / 0 / 0 | 采样没触发闪白判据，不能排除局部破图、撕裂或其它时间段的闪白 |

## 修改与边界

- [键盘传输](../package/yoga-input-lab/YogaQup0KeyboardNative.h) 去掉相邻的重复所有权扫描。已准备 RX 后若电平消失，最多增加三轮有界只读复核。仍需新低电平、完整资源检查和实时所有权才能发出命令。保留原触控板解析。已证实中断清除后又到达的事件留给 drain，无法确认清除时仍拒绝。
- [MDSS](../package/yoga-dpu/YogaMdssPlatform.h) 按 [GCC HF AXI](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/gcc-x1e80100.c#L2991-L3004) 与 [branch2](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/clk-branch.c#L43-L81) 区分使能、硬件门控和 FSM ON。确认继承的电源、时钟、双管线和三块已保留的低地址缓冲区。读拒绝立即停止。没有改写时钟、SMMU 或固件授权。
- [帧捕获](../package/yoga-display/YogaXr10Frame.h) 和[原生队列](../package/yoga-display/YogaScanoutRing.h) 补查顶部 80 行的可见色彩位。旧稀疏网格从第 40 行开始。无硬件故障时，未发布的源图变化可重新取帧。只有同一代、同一布局的固件输出允许沿用未发布块掩码。每次读取当前来源，成功发布后才清空掩码。重置、换代、取消和计时失败都保留全量重绘保护。此路径仍会在 CPU 上转换像素。
- [NativeMetal 固定输入](https://github.com/UniXNU/NativeMetal/tree/cb6ca421255af4d34d3e05e18195835dc6f2e3f8) 包含 [#81](https://github.com/UniXNU/NativeMetal/pull/81)、[#84](https://github.com/UniXNU/NativeMetal/pull/84)、[#85](https://github.com/UniXNU/NativeMetal/pull/85)。保留 X1-85 芯片参数。只为 b3a8 引入 550/551 的打包颜色与独立 R8 通道。552 的私有离屏 FP16 用途由上游处理。不能将 A750 的 UBWC 验证视为 X1-85 真机验证。

## 离线对照

使用[固定依赖和完整矩阵命令](yoga-native-drivers.md#离线复现)，将 `n` 指向 `cb6ca421255af4d34d3e05e18195835dc6f2e3f8` 的洁净检出。`NativeAdrenoMetalV2.mm` 的 SHA-256 为 `985a3e829781ba347e0be4c1564a3ae3966bf8a1ef852b966a1986689537a68d`。`tests/yoga-native-link.py --self-test` 检查回执校验器。正式链接还须验证同一提交的 `driver-link.json` 与 `link-report.json`，包括 14 个强入口和 3 个生产者入口。

| 用例 | #133 对照 | 后续实现 |
| --- | --- | --- |
| 6 组固定短脉冲，宽度为 8 次模拟寄存器读，周期为 17、24、30、32、35、67 | 0/6 帧 | 6/6 帧。只覆盖这些波形 |
| X1-85 重叠绘制 `GRAS_SC_CNTL` | `0x0a` | `0x1a` |
| 分段后状态恢复、纹理 / 采样器重新绑定 | 0、0 / 0 | 1、1 / 1 |
| 六种更新范围各连续取消两次，累计输出字节 | 按六次全屏重绘计算 130007040 | 34868736，逐像素对照相同 |
| WSL 普通内存，静止串行帧，重复两次中位数 | 0.974–0.995 毫秒 | 1.115–1.157 毫秒。额外开销含顶栏复核 |

QEMU 用户态重放使用替身硬件，不能评估实际脉冲间隔、系统合成或可见帧率。上游与本机的提交测试夹具退出时均有 644 笔未释放分配，合计 2621832 字节，主回归单独核对相同分配栈。未确认设备存在同样泄漏。**新代码 Hardware: NOT RUN**。

## 一次启动的验收顺序

1. 进入桌面后静置，再单击方向键、输入一小串字符、长按后松开、切换两次大写锁定。只看响应、松开和计数，不采集内容。
2. 松开所有键，连续展开菜单、打开和关闭此前易破图的窗口。分别观察顶栏、窗口内容和背景。再拖动窗口、双指滚动，同时测试松开按键。
3. 最后一次操作后给日志写入留出时间。读取 CRC 有效的新序号，按时间段对照下列计数。保持 #133 可回退。

| 字段 | 解释 |
| --- | --- |
| `ykb_recheck` | 启动复核 / 复核成功发命令 / 再锁存 / 最早中断退出码 / 两次 GPIO 门控起点的最大间隔（微秒，255 饱和）。命令数要与 `ykb_frames`、`ykb_down/up`、`ykb_hold` 分开看 |
| `fb_gate` | 解码器给出具体分支、拒因、是否见过 HWCG 与 FSM ON、首个 DP3 问题、预留槽查询结果。未尝试的项保持未知。必须看到 `fb_flip` 第三项随提交增加才能确认原生输出 |
| `xr10_retry` | 读前沿用基线 / 携带待修复块 / 固件路径顶部校验失败。前两项不代表已经上屏 |
| `gpu_move` | 写入记录变化 / 全局代次变化 / 未识别的全局提交前缀变化。全局代次优先，不能从它直接推断当前窗口内容被写坏 |
