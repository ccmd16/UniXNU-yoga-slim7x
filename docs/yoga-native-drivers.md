# Yoga 83ED 内置键盘、图形渲染与屏幕输出

[#140 复盘及测试判据](yoga-140-review.md) 记录了 90.103 Hz 实测时序与零拷贝拒绝原因。[#139](yoga-139-review.md) 记录了 23,262 次 TLMM 中断、0 次回退。另见 [#137 日志说明](yoga-137-review.md)。下表为 #130 至 #135 的历史对照。#140 后的修改仅做离线验证。Hardware: NOT RUN。

| 部分 | 原机已知现象 | 本次进入实际代码的改动 | 还缺哪一步 |
| --- | --- | --- | --- |
| 键盘 | 18 个报告，6 按 5 放，最后一次保持 42,961 ms | GPIO67 经 TLMM 汇总线唤醒 QUP0 工作循环，松键后留 32 ms 快速读取窗口 | 确认中断能收到实际的按下和释放报告 |
| 图形 | 2,002 个原始影子样本有 12 次亮度升高 | 双平面导入、单队列进度、CPU 读取时机 | 用相同窗口操作区分正常动画、源图异常和面板撕裂 |
| 内屏 | 2,003 次 XR10 复制，缺少面板锁存证据 | 从启动显示接管 DP3，通过 SMMU CB4 映射 IOSurface、提交双 VIG 地址并异步确认锁存 | 核对固件实际 SMMU 模式，确认面板在原生缓冲间切换 |

## 键盘

[生产 owner](../package/yoga-input-lab/YogaQup0KeyboardOwner.cpp) 保持 QUP0 唯一传输所有者。计时器与 [IOInterruptEventSource](../package/yoga-input-lab/YogaKeyboardIrq.h) 在同一工作循环依次处理键盘和触控板。中断只唤醒工作循环。准备好读取后，原生键盘在启动传输前确认一次 GPIO 低电平。Caps Lock 回调只更新原子邮箱，QUP 工作循环取出状态后写灯。空唤醒、LED 写入、沉默、超时均不能产生释放报告。

- 复用了 [国光同型号驱动](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input) 的低电平唤醒与漏中断回退思路。已有 Snapintosh 固定版本继续承担真实 HID 解析。
- 在固定的 [ArmCpu](https://github.com/UniXNU/ArmCpu/blob/7620b6517dd101e13467d1bf7eb27602ea6b2d2a/ArmCpu.cpp) 上依次应用 Hamoa、QUP0、[专用中断补丁](../patches/armcpu/yoga-tlmm-gpio67.patch)。[GIC 层](../package/yoga-input-lab/YogaArmCpuDomain.h) 负责 TLMM 的 SPI 208 / INTID 240。QUP0 本体 INTID 405 保持独立。
- [GPIO67 中断域](../package/yoga-input-lab/YogaGpio67Domain.h) 取得授权后只映射 GPIO67 的 4 KiB 可写窗口。[TLMM 核心](../package/yoga-input-lab/X1ETlmmIrqCore.h) 保存原始配置，先以屏蔽状态接管。收到本线中断时屏蔽并确认子中断，唤醒工作循环，在电平回高后重新使能。撤销时先停父回调，再恢复原配置。触板 GPIO3 保留原来的采样路径。
- 只有实际按键报告能更新 32 ms 快速读取窗口。中断回调和定时器分别触发读取，计时器先取走的报告不计入中断报告。
- 正常按键保持期间，消失的低脉冲可以触发一次当前状态查询。只有收到两次有效、独立的全松开应答才确认遗漏的释放。修饰键、消费键、触板按住和无效返回均不能凭此产生释放。

## GPU 完成与颜色

1. [NativeMetal 导入](../tools/build-yoga-gpu-addon-ci.py) 保留平面偏移和间隔，行距缺失时只补行距。两种重载共用 [b3a8 几何校验](../package/yoga-metal/YogaB3A8.h)。每个平面的最后一个可见字节必须落在下一平面或分配结束之前。颜色平面 4 字节，透明度平面 1 字节。显示端要求显式有效行距。当前 PM4 写出 BGR10A2 UNORM，按 0–1023 转换。[BGRA10_XR_sRGB](https://developer.apple.com/documentation/metal/mtlpixelformat/bgra10_xr_srgb) 不能当作这里的四字节平面。未复制其他机型的色域范围。
2. [Adreno740 固定输入](https://github.com/UniXNU/Adreno740/blob/fabdf173f4de125f4e5d09c961539658694e95f6/NativeAdrenoSubmit.cpp#L611-L645) 单队列在正常提交时不更新抢占模式的全局计数。原版完成第一项工作后，硬件已发/已完成为 1/1，软件全局为 0/0，单环已完成为 1。[板级编译适配](../scripts/yoga_adreno_source.py) 在隔离目录生成源码，使用环自身的已发进度，同时保留软件完成时的活动任务检查。三个上游源文件均校验 SHA-256。
3. [发布器](https://github.com/UniXNU/Adreno740/blob/fabdf173f4de125f4e5d09c961539658694e95f6/NativeAdrenoPublish.cpp#L386-L411) 会在处理导入缓冲期间释放锁。测试中硬件进度已到 2，软件仍为 0，随后依次到 1、2。[读取条件](../scripts/yoga-retirement.patch) 要求配对 XR10 路径的两个进度都达到首次取得的目标。硬件先完成时，只用 200 µs 计时器异步复核，避免重复触发同一个硬件完成中断。恢复代次或故障代次变化后保留原画面，交给原有队列取消该请求。全局进度可能包含无关进程的工作，仍需评估等待成本。

4. [生产者复核](../package/yoga-display/YogaCapture.inc) 在取帧和发布之间复核写入代次。使用 Adreno 提交锁保护的目标记录，核验描述符大小及首、中、末页，无法定位目标时要求全局进度稳定。配对 BGRA 首帧、XR10、原生提交和回退复制都有相应检查。新写入会使本次准备失效，重试使用新的快照。取消或计时器设置失败时撤销等待，保留已确认的画面。
5. [并发重放](../tests/yoga-present-race.py) 在 256 × 800 的合成窗口中避开旧采样位置改变源图。旧路径放过 102,400 个过期像素，新路径丢弃该次准备并允许重试。这项检查覆盖记录在 GPU 队列中的更新。独立用户态 CPU 写入若未产生 GPU 提交，仍可能逃过代次检查。尚不能把实机闪白归因于这个竞态。

## 显示资源与回退

[板级资源层](../package/yoga-dpu/YogaMdssPlatform.h) 在主屏启动后使用同一工作循环接管 `/arm-io/yoga-mdss`。独占打开、供电、显示时钟以及 DP3 和 INTF5 双计数验证后，才能申请显示 DMA 资源。固件未启动 INTF5 帧行计数时，驱动先启用计数。视频模式下 Vsync 分支只做观测。沿用固件当前 eDP 模式，实测 45–125 Hz 才进入接管。

带 `mdss-smmu-cb4` 授权的配置使用 [DpuSmmu](../package/yoga-dpu/YogaDpuSmmu.h) 校验固定的流绑定和 CB4 初始状态，保留固件上下文并建立供 DPU 读取的 IOSurface 页表。四个 32 MiB IOVA 窗口按需复用，槽位未命中时更新并同步对应页表和 TLB。当前槽位重提不再触发一次 GOP 全帧复制。

[双 VIG 提交](../package/yoga-dpu/YogaVigScanout.h) 先保存固件源地址和格式。仅在显式请求 XR 范围转换时读取并保存 PCC。提交后异步核对刷新位、帧号和两条管线。恢复时先确认固件画面锁存，才可撤回映射。早期没有 CB4 授权的配置仍使用[私有缓冲队列](../package/yoga-display/YogaScanoutRing.h)，其 `fb_flip` 不能证明 IOSurface 直扫。

## 离线复现

下列历史主机结果对应 `69f5b32fd6d041d7207c3f72615fff370871de20` 上的未提交修改。`porting.toml` 中的该 SHA 标识基线，不代表只检出该提交即可复现。命令中的 `core` 指向 UniXNU `6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4`，`ref` 与下文 `D` 相同，`m=$ref/metal`。

使用 AArch64 Linux、Clang、LLVM、QEMU 用户态及已缓存的 Rust 依赖。沿用 [固定源版本](yoga-130-review.md) 的 `S`（Snapintosh 源根）、`U`（国光 native-display）、`G`（GopFramebuffer Git 检出）和 `n`（NativeMetal `24d15979cf470f90b312c2c5db42f41a80638e0b` 的未修改源码目录）。`m/gpu-review-kits` 包含 AdrenoPM4 `282606b528b2595bc4274ea7490b62b323f35a5f` 与 ArmSmmu4K `83969cd874503e65997ff7639f7dcf3d0a92cd17`。若框架已备齐两个 kit，可省略 `--kits`。

```sh
python3 -B tests/yoga-driver-review.py ../../UniXNU "$S" "$U" "$G" "$n" \
  --layout-git git.exe --kits "$m/gpu-review-kits" \
  --arm-vm-init "$D/mdss-reservation/xnu/osfmk/arm64/arm_vm_init.c" \
  --owned-armcpu "$D/gpio-gic/yoga-qup0-irq-lease.cpp"
SANITIZE=1 python3 -B tests/yoga-adreno-retire.py ../../UniXNU --kits "$m/gpu-review-kits" --original
SANITIZE=1 python3 -B tests/yoga-adreno-retire.py ../../UniXNU --kits "$m/gpu-review-kits"
```

`D` 是独立验证目录。传入未打补丁的 xnu-12377.121.6 `arm_vm_init.c` 和固定版 ArmCpu 仅应用 `hamoa-12-cpu.patch`、`yoga-qup0-irq-lease.patch` 后的中间文件。脚本校验两者摘要。需要 `dtc`。在原生 Linux 使用 Git 检出时省去 `--layout-git git.exe`。

第一条跑四组功能检查。后两条是保留的严格泄漏检查，测试程序退出时两边均返回失败。原版和修改版各报告 644 笔、2,621,832 字节仍分配，按类型、字节数、数量和分配栈前三帧分组得到相同的 62 组。主矩阵中的 `--compare-fixture` 验证相同的已知结果并单列 `KNOWN LEAK`，任何新增、消失或改变的分组都会让对照失败。该结果尚不能确定实机的内存生命周期。

以下数字来自旧版离线对照，本次 TLMM、CB4 和双 VIG 验证另见 [porting.toml](../porting.toml)。

- 键盘通过 1,248 项供体检查、71 个中断路由场景、81 个旧版中断域条件、28 个脉冲场景和 548 处拒绝后无继续访问验证。传输对象已按 arm64e 编译。IOKit 事件源的测试使用主机替身。
- 显示通过 45 处提交和 41 处锁存时撤销的检查。普通内存上的双 VIG、两轮三缓冲、计时器失败、旧回调、同地址新请求、休眠、时钟冻结及恢复顺序在 ASan/UBSan 和 QEMU 用户态校验。arm64e 独立链接确认注册状态与换帧队列各只有一份。
- GPU 运行固定提交的真实任务队列、PM4 发包、两个 IOSurface 导入片段和 29 个筛选的 Rust 测试。54 个 SYSMEM 和 9 个 GMEM 组合通过，覆盖 X1-85、A740、A750 及三种屏障设置。QEMU 重放使用 AArch64 用户态和替身硬件。独立扩展测试里 [上轮的两处上游断言](yoga-130-review.md) 仍需单独处理。
- ArmCpu 分发代码在 ASan/UBSan 和 AArch64 QEMU 用户态各完成 8,192 次中断、96 次重接及并发撤销。显示域测试覆盖 117 个流匹配项、252 个故障读取点和 30 项映射失败。设备树测试用实际转换器生成 18,212 字节 ADT，计入最长 USB 后缀的参数为 1,006 字节。
- 真实 macOS 编译和链接使用原 [stage1-kernel 工作流](../.github/workflows/stage1-kernel.yml)。只有 `driver-link.json` 与 `link-report.json` 由同轮结果生成、摘要及 ABI 一致，才记录链接通过。平台归属、实机延迟和画面质量单独验收。

[首次完整链接 #131](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50511826207) 的源码为 `575316d7fcd9a7626761dfa943e5f9cc907f3edb`。核对了两份 JSON、13 个强定义、87 个保留驱动族，以及键盘 334 槽和指针 326 槽。后续修订还要独立检查 GPU 激活、写入代次和软件退休三个入口。每次仅接受本轮 SHA 和同轮链接结果。该工作流不生成启动包。

## 下一次硬件验收前

1. 使用 `python3 tools/yoga-native-io-summary.py --snapshot <已复制的本轮日志>` 核对校验、序列与计数。加 `--previous` 可查看上个有效快照。摘要不输出按键内容。未知字段留空，超长记录显式标记 `record_omitted=1`，不拼接缺失的区间。
2. 检查 `keyboard.irq.path` 是否为 `irq_reports`，按键区间核对 `interval.ykb_tlmm.irqs`、`interval.ykb_irq.reports` 是否增长。检查 `display.cb4`，拖动窗口期间观察相邻心跳的 `interval.activity` 是否为 `cb4_zero_copy`。空闲时看累计值，不能据零增量认定失败。
3. 同一轮依次测试无按键下的窗口出现与消失、单击方向键后松开、连续输入、长按与松开、触板滚动中松键、拖动窗口。按区间对照下表的增量，保留键盘、显示、GPU 各自的结果。不得从单个计数推断刷新率或判定闪白消失。

| 字段 | 顺序和判据 |
| --- | --- |
| `ykb_tlmm` | GPIO67 中断总数 / 汇总线无匹配次数 / 连续漏中断数 / 退出原因。前两项为 32 位。只有无匹配计数增长时，不能证明键盘中断到达 |
| `ykb_irq` | 状态 / 唤醒 / 中断回调消费的报告 / 回退次数。状态 1 为活跃，2 拒绝、3 撤销、4 风暴、5 漏中断、13 恢复失败、15 等待电源通知、17 屏蔽等待回高。结合 `ykb_down`、`ykb_up` 和 `ykb_hold` 核对释放 |
| `ykb_arm` | TLMM 标志（位 0 风暴、位 1 访问故障）/ 保留 / 使能尝试 / 成功 / 低电平排空。无 `ykb_tlmm` 的旧日志仍按历史编码解读 |
| `ykb_led` | LED 输出发送 / 拒绝 / 故障 / 延后。与 Caps Lock 切换时的按下和释放一起核对 |
| `fb_mdss` | 状态 / 最近拒绝 / DMA 原因 / 缓冲原因。17 仅有计时，18 已连接原生通道。CB4 错误另看 `fb_cb4` |
| `fb_cb4` | `cbMaps / cbFlips / cbRestores / cbFsr / cbReason / cbFar`。仅有映射还未确认换帧。直扫时映射可复用，换帧数增长，恢复和 `xr10_copies` 无增量，故障和原因均为零。发生错误时保留 64 位设备故障地址，原因 256 指向 VIG 事务 |
| `fb_gate` | `display.clock_gate` 中高四位按位 28 至 31 记录 Vsync 未开启、Vsync 读取失败、DP3 共享时钟运行、驱动开启 INTF5 计数 |
| `gpu_sw` | 查询不可用 / 硬件先完成 / 恢复或故障代次变化。前两项为查询次数，不能当作损坏帧数 |
| `fb_flip` | 原生队列安装 / 提交 / 锁存确认 / 恢复 GOP / 受阻。结合 `fb_dp3` 的真实硬件采样、`fb_wash` 与原始影子变化，分别判断画面、输出路径与频率 |
| `gpu_guard` | 已跟踪的目标 / 使用全局进度 / 代次改变 / 不可用 / 其他。重试会增加次数 |
| `fb_native` | 成功退休的 XR10 / BGRA / 清屏 / 准备与提交累计微秒 / 等待确认累计微秒 / 合计超过 16,667 微秒的帧数。等待包含采样调度开销，不能换算成面板实际刷新率 |
