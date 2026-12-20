# Yoga 83ED 内置键盘、图形渲染与屏幕输出

最新实机证据和后续修复见 [#133 复盘](yoga-133-review.md)。下表和离线结果保留 [#130 对照](yoga-130-review.md) 到 #132 的历史记录。独立驱动分支只生成编译和链接证据。

| 部分 | 原机已知现象 | 本次进入实际代码的改动 | 还缺哪一步 |
| --- | --- | --- | --- |
| 键盘 | 18 个报告，6 按 5 放，最后一次保持 42,961 ms | GPIO67 经 PDC88 唤醒 QUP0 工作循环，松键后留 32 ms 快速读取窗口 | 确认中断能收到实际的按下和释放报告 |
| 图形 | 2,002 个原始影子样本有 12 次亮度升高 | 双平面导入、单队列进度、CPU 读取时机 | 用相同窗口操作区分正常动画、源图异常和面板撕裂 |
| 内屏 | 2,003 次 XR10 复制，缺少面板锁存证据 | 从启动显示接管 DP3，处理三缓冲、双管线地址、换帧确认与超时恢复 | 核对固件实际 SMMU 模式，确认面板在原生缓冲间切换 |

## 键盘

[生产 owner](../package/yoga-input-lab/YogaQup0KeyboardOwner.cpp) 保持 QUP0 唯一传输所有者。计时器与 [IOInterruptEventSource](../package/yoga-input-lab/YogaKeyboardIrq.h) 在同一工作循环依次处理键盘和触控板。中断只唤醒工作循环。准备好读取后，在设置长度和启动传输前复核真实 GPIO。空唤醒、LED 写入、沉默、超时均不能产生释放报告。

- 复用了 [国光同型号驱动](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input) 的低电平唤醒与漏中断回退思路。已有 Snapintosh 固定版本继续承担真实 HID 解析。
- [sheng](https://github.com/UniXNU/UniXNU-sheng/blob/c47c499ceeb150dc9306ece997b72ccffcb27d51/package/KeyboardProbe.cpp#L402-L421) 共享 SPI，国光会自行配 TLMM。当前 Yoga 的 GPIO 映射是只读的。[Linux 引脚表](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-x1e80100.c#L1778) 和 [父中断域选择](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-msm.c#L1471-L1487) 允许两种路线。TLMM 汇总线为 SPI 208 / INTID 240，PDC 输入 88 对应 SPI 563 / INTID 595。QUP 本体的 INTID 405 保持独立。
- 在固定的 [ArmCpu](https://github.com/UniXNU/ArmCpu/blob/7620b6517dd101e13467d1bf7eb27602ea6b2d2a/ArmCpu.cpp) 上依次复现 Hamoa、QUP0、[专用中断补丁](../patches/armcpu/yoga-tlmm-gpio67.patch)。[GIC 层](../package/yoga-input-lab/YogaArmCpuDomain.h) 保留一个不复用的入口，回调对象可撤销。只有独占 QUP0 且未被占用的低电平输入才允许接入。硬中断屏蔽 INTID 595 并用 [IOInterruptEventSource](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/Kernel/IOInterruptEventSource.cpp#L507-L516) 唤醒工作循环。撤销先封住新回调，排空在途回调，再断开事件源。
- [PDC 层](../package/yoga-input-lab/YogaGpio67Domain.h) 依据 [Hamoa 中断范围](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/hamoa.dtsi) 和 [PDC 驱动](https://github.com/torvalds/linux/blob/master/drivers/irqchip/qcom-pdc.c) 校验版本与引脚范围。AP 侧 v3.0 的 bank 2 读偏移为 `0x18`，写别名为 `0x10`。v3.2 使用本线使能位。只处理本线且保留其它位。不会写 TLMM、切换 PDC 全局模式或清除其它设备的 pending。无法确认归属或恢复时放弃这条中断。
- 无交接时继续轮询。实测驱动夹具的冷路径从首次确认低电平到 CMD0 有 90 次读操作，预备状态为 14 次。提前准备把工作移到采样之前，不能捕获完全落在调度间隙的短脉冲。32 ms 只由真实报告更新，空闲轮询和触板活动不会永久延长该窗口。

- 正常按键保持期间，消失的低脉冲可以触发一次当前状态查询。只有收到两次有效、独立的全松开应答才确认遗漏的释放。修饰键、消费键、触板按住和无效返回均不能凭此产生释放。
- 修正同一次电平中断的定时补读被反复算作新中断的问题。最多快速补读 8 次。电平仍低时保持父线屏蔽，触板照常处理，回高后复核再开放。真实空唤醒连续达到 8 次时冷却 250 ms，再试一次。无资源归属时保留轮询。

## GPU 完成与颜色

1. [NativeMetal 导入](../tools/build-yoga-gpu-addon-ci.py) 保留平面偏移和间隔，行距缺失时只补行距。两种重载共用 [b3a8 几何校验](../package/yoga-metal/YogaB3A8.h)。每个平面的最后一个可见字节必须落在下一平面或分配结束之前。颜色平面 4 字节，透明度平面 1 字节。显示端要求显式有效行距。当前 PM4 写出 BGR10A2 UNORM，按 0–1023 转换。[BGRA10_XR_sRGB](https://developer.apple.com/documentation/metal/mtlpixelformat/bgra10_xr_srgb) 不能当作这里的四字节平面。未复制其他机型的色域范围。
2. [Adreno740 固定输入](https://github.com/UniXNU/Adreno740/blob/fabdf173f4de125f4e5d09c961539658694e95f6/NativeAdrenoSubmit.cpp#L611-L645) 单队列在正常提交时不更新抢占模式的全局计数。原版完成第一项工作后，硬件已发/已完成为 1/1，软件全局为 0/0，单环已完成为 1。[板级编译适配](../scripts/yoga_adreno_source.py) 在隔离目录生成源码，使用环自身的已发进度，同时保留软件完成时的活动任务检查。三个上游源文件均校验 SHA-256。
3. [发布器](https://github.com/UniXNU/Adreno740/blob/fabdf173f4de125f4e5d09c961539658694e95f6/NativeAdrenoPublish.cpp#L386-L411) 会在处理导入缓冲期间释放锁。测试中硬件进度已到 2，软件仍为 0，随后依次到 1、2。[读取条件](../scripts/yoga-retirement.patch) 要求配对 XR10 路径的两个进度都达到首次取得的目标。硬件先完成时，只用 200 µs 计时器异步复核，避免重复触发同一个硬件完成中断。恢复代次或故障代次变化后保留原画面，交给原有队列取消该请求。全局进度可能包含无关进程的工作，仍需评估等待成本。

4. [生产者复核](../package/yoga-display/YogaCapture.inc) 在取帧和发布之间复核写入代次。使用 Adreno 提交锁保护的目标记录，核验描述符大小及首、中、末页，无法定位目标时要求全局进度稳定。配对 BGRA 首帧、XR10、原生提交和回退复制都有相应检查。新写入会使本次准备失效，重试使用新的快照。取消或计时器设置失败时撤销等待，保留已确认的画面。
5. [并发重放](../tests/yoga-present-race.py) 在 256 × 800 的合成窗口中避开旧采样位置改变源图。旧路径放过 102,400 个过期像素，新路径丢弃该次准备并允许重试。这项检查覆盖记录在 GPU 队列中的更新。独立用户态 CPU 写入若未产生 GPU 提交，仍可能逃过代次检查。尚不能把实机闪白归因于这个竞态。

## 显示资源与回退

[板级资源层](../package/yoga-dpu/YogaMdssPlatform.h) 在主屏启动后使用同一工作循环接管 `/arm-io/yoga-mdss`。独占打开、供电、显示时钟以及 DP3 和 INTF5 双计数验证后，才能申请显示 DMA 资源。[板级约束](yoga-dpu-dp3.md) 列出固定窗口、实际访问和恢复流程。该实现沿用固件的 eDP 模式，保留 GOP 作为开机和异常恢复路径。

高内存布局排除了低端 DMA32 页，普通内核分配可能无法得到可用显存。[XNU 早期预留](../patches/xnu/yoga-8g-bootstrap.patch) 只接受已由 DarwinBoot 交接、未被普通 VM 采用的低端连续内存。排除固件缓冲、加载输入和保留区。启动配置强制 `outside-bs=0 outside-splash-tail=0`，不额外追加同名参数。为满足 1,023 字节上限，该配置省去两个只读 USB 诊断开关，保留 USB 根存储与输入。已有配置保持原样。

具备交接后，[提交队列](../package/yoga-display/YogaScanoutRing.h) 在三个 21,667,840 字节的私有缓冲中排除当前和上一帧，将已同步的 XR10 转成线性 BGRA8888。共需约 62 MiB 的独立像素存储，另保留固件缓冲。每次换帧只改两个源地址并提交 CTL0，等待帧号前进、刷新完成和两个地址一致。[完成处理](../package/yoga-display/YogaNativeFlip.inc) 绑定请求序号、注册代次及电源代次。50 ms 进入排空，100 ms 截止或授权失效时保留仍可能被扫描的缓冲。只有固件缓冲再次锁存才能重试 GOP。没有直接扫描 IOSurface、改变刷新率或启用 90 Hz。

DP3 接管期间，纯 BGRA 首帧和清屏请求也按队首身份处理。等待供电和首次计数器校准时发生关开屏会重新校准。回退前把实际锁存的上一帧完整复制并核对到固件缓冲，再提交恢复。配对路径的 BGRA 及 XR10 标量回退先完成私有暂存，再复核生产者和请求。内存不足或队首被撤销时保留旧帧。回退复制仍受扫描时序影响。

## 离线复现

使用 AArch64 Linux、Clang、LLVM、QEMU 用户态及已缓存的 Rust 依赖。沿用 [固定源版本](yoga-130-review.md) 的 `S`（Snapintosh 源根）、`U`（国光 native-display）、`G`（GopFramebuffer Git 检出）和 `n`（当前 NativeMetal 源根见 [#133 复盘](yoga-133-review.md#离线对照)）。`m/gpu-review-kits` 包含 AdrenoPM4 `282606b528b2595bc4274ea7490b62b323f35a5f` 与 ArmSmmu4K `83969cd874503e65997ff7639f7dcf3d0a92cd17`。若框架已备齐两个 kit，可省略 `--kits`。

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

- 键盘通过 1,248 项供体检查、71 个中断路由场景、81 个 PDC 条件、28 个脉冲场景和 548 处拒绝后无继续访问验证。传输对象已按 arm64e 编译。IOKit 事件源的测试使用主机替身。
- 显示通过 45 处提交和 41 处锁存时撤销的检查。普通内存上的双 VIG、两轮三缓冲、计时器失败、旧回调、同地址新请求、休眠、时钟冻结及恢复顺序在 ASan/UBSan 和 QEMU 用户态校验。arm64e 独立链接确认注册状态与换帧队列各只有一份。
- GPU 运行固定提交的真实任务队列、PM4 发包、两个 IOSurface 导入片段和 29 个筛选的 Rust 测试。54 个 SYSMEM 和 9 个 GMEM 组合通过，覆盖 X1-85、A740、A750 及三种屏障设置。QEMU 重放使用 AArch64 用户态和替身硬件。独立扩展测试里 [上轮的两处上游断言](yoga-130-review.md) 仍需单独处理。
- ArmCpu 分发代码在 ASan/UBSan 和 AArch64 QEMU 用户态各完成 8,192 次中断、96 次重接及并发撤销。显示域测试覆盖 117 个流匹配项、252 个故障读取点和 30 项映射失败。设备树测试用实际转换器生成 18,212 字节 ADT，计入最长 USB 后缀的参数为 1,006 字节。
- 真实 macOS 编译和链接使用原 [stage1-kernel 工作流](../.github/workflows/stage1-kernel.yml)。只有 `driver-link.json` 与 `link-report.json` 由同轮结果生成、摘要及 ABI 一致，才记录链接通过。平台归属、实机延迟和画面质量单独验收。

[首次完整链接 #131](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50511826207) 的源码为 `575316d7fcd9a7626761dfa943e5f9cc907f3edb`。核对了两份 JSON、13 个强定义、87 个保留驱动族，以及键盘 334 槽和指针 326 槽。后续修订还要独立检查 GPU 激活、写入代次和软件退休三个入口。每次仅接受本轮 SHA 和同轮链接结果。该工作流不生成启动包。

## 下一次硬件验收前

1. 使用 `python3 tools/yoga-native-io-summary.py --snapshot <已复制的本轮日志>` 核对校验、序列与计数。加 `--previous` 可查看上个有效快照。摘要不输出按键内容。未知字段留空，超长记录显式标记 `record_omitted=1`，不拼接缺失的区间。
2. 检查 GPIO67 进入活跃状态且计数增长。显示先看 `fb_mdss`，再看同一代次内 `fb_flip` 的第三项是否随提交增长。GOP 恢复和固件委托失败各自记录。
3. 同一轮依次测试无按键下的窗口出现与消失、单击方向键后松开、连续输入、长按与松开、触板滚动中松键、拖动窗口。按区间对照下表的增量，保留键盘、显示、GPU 各自的结果。不得从单个计数推断刷新率或判定闪白消失。

| 字段 | 顺序和判据 |
| --- | --- |
| `ykb_irq` | 状态 / 唤醒 / 消费报告 / 回退次数。状态 1 只说明已启动，须看实际报告增量。7–14 包括引脚、PDC、父域与回读失败，15 为等待电源通知，16 为等待排空，17 为屏蔽等待回高，18 为空唤醒冷却。结合 `ykb_down`、`ykb_up` 和 `ykb_hold` 核对释放 |
| `fb_mdss` | 状态 / 最近拒绝 / DMA 原因 / 缓冲原因。17 仅有计时，18 已连接原生通道。DMA 8 表示存在地址翻译，14 表示上下文不匹配，15 表示旁路配置。保留固件原有映射 |
| `gpu_sw` | 查询不可用 / 硬件先完成 / 恢复或故障代次变化。前两项为查询次数，不能当作损坏帧数 |
| `fb_flip` | 原生队列安装 / 提交 / 锁存确认 / 恢复 GOP / 受阻。结合 `fb_dp3` 的真实硬件采样、`fb_wash` 与原始影子变化，分别判断画面、输出路径与频率 |
| `gpu_guard` | 已跟踪的目标 / 使用全局进度 / 代次改变 / 不可用 / 其他。重试会增加次数 |
| `fb_native` | 成功退休的 XR10 / BGRA / 清屏 / 准备与提交累计微秒 / 等待确认累计微秒 / 合计超过 16,667 微秒的帧数。等待包含采样调度开销，不能换算成面板实际刷新率 |
