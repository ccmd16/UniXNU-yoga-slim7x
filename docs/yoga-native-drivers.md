# Yoga 83ED 内置键盘、图形渲染与屏幕输出

代码基线为 `lab/yoga-driver-review` 的 `a7198e2a56a35f90ba1828376c41e796fcb6b312`。最近的实机证据仍为 [#130](yoga-130-review.md)。**Hardware: NOT RUN**。本次没有生成启动包，也没有改启动盘、引导参数或设备树授权。

| 部分 | 原机已知现象 | 本次进入实际代码的改动 | 还缺哪一步 |
| --- | --- | --- | --- |
| 键盘 | 18 个报告，6 按 5 放，最后一次保持 42,961 ms | 共享 QUP 工作循环接入电平中断，松键后留 32 ms 快速读取窗口 | 平台持有并交接 GPIO67，确认实际按下与释放 |
| 图形 | 2,002 个原始影子样本有 12 次亮度升高 | 双平面导入、单队列进度、CPU 读取时机 | 用相同窗口操作区分正常动画、源图异常和面板撕裂 |
| 内屏 | 2,003 次 XR10 复制，缺少面板锁存证据 | Hamoa DP3 双管线换帧、三缓冲、超时恢复与会话撤销 | 平台取得 MDSS 和显示 SMMU，确认引导模式与 VIG 布局 |

## 键盘

[生产 owner](../package/yoga-input-lab/YogaQup0KeyboardOwner.cpp) 保持 QUP0 唯一传输所有者。计时器与 [IOInterruptEventSource](../package/yoga-input-lab/YogaKeyboardIrq.h) 在同一工作循环依次处理键盘和触控板。中断只唤醒工作循环。准备好读取后，在设置长度和启动传输前复核真实 GPIO。空唤醒、LED 写入、沉默、超时均不能产生释放报告。

- 复用了 [国光同型号驱动](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input) 的低电平唤醒与漏中断回退思路。已有 Snapintosh 固定版本继续承担真实 HID 解析。
- [sheng](https://github.com/UniXNU/UniXNU-sheng/blob/c47c499ceeb150dc9306ece997b72ccffcb27d51/package/KeyboardProbe.cpp#L402-L421) 共享 SPI，国光会自行配 TLMM。当前 Yoga 的 GPIO 映射是只读的。[Linux 引脚表](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-x1e80100.c#L1778) 和 [父中断域选择](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-msm.c#L1471-L1487) 允许两种路线。TLMM 汇总线为 SPI 208 / INTID 240，PDC 输入 88 对应 SPI 563 / INTID 595。QUP 本体的 INTID 405 保持独立。
- [ArmCpu](https://github.com/UniXNU/ArmCpu/blob/7620b6517dd101e13467d1bf7eb27602ea6b2d2a/ArmCpu.cpp#L1341-L1387) 缺少可按客户端卸载的外设路由。SoC 所有者须先注册中断域，确保 open 期间域有效，再把专属 GPIO67 的 IOService 放到已打开的 QUP 提供者上，属性为 `yoga-keyboard-irq-service`。只在完成解复用和独占打开后启用索引 0。撤销先屏蔽并排空，再移除服务。不能填一个控制器名字代替注册，[XNU 查找](https://github.com/apple-oss-distributions/xnu/blob/main/iokit/Kernel/IOPlatformExpert.cpp#L446-L463) 可能一直等待。
- 无交接时继续轮询。实测驱动夹具的冷路径从首次确认低电平到 CMD0 有 90 次读操作，预备状态为 14 次。提前准备把工作移到采样之前，不能捕获完全落在调度间隙的短脉冲。32 ms 只由真实报告更新，空闲轮询和触板活动不会永久延长该窗口。

## GPU 完成与颜色

1. [NativeMetal 导入](../tools/build-yoga-gpu-addon-ci.py) 保留平面偏移和间隔，行距缺失时只补行距。两种重载共用 [b3a8 几何校验](../package/yoga-metal/YogaB3A8.h)。每个平面的最后一个可见字节必须落在下一平面或分配结束之前。颜色平面 4 字节，透明度平面 1 字节。显示端要求显式有效行距。当前 PM4 写出 BGR10A2 UNORM，按 0–1023 转换。[BGRA10_XR_sRGB](https://developer.apple.com/documentation/metal/mtlpixelformat/bgra10_xr_srgb) 不能当作这里的四字节平面。未复制其他机型的色域范围。
2. [Adreno740 固定输入](https://github.com/UniXNU/Adreno740/blob/fabdf173f4de125f4e5d09c961539658694e95f6/NativeAdrenoSubmit.cpp#L611-L645) 单队列在正常提交时不更新抢占模式的全局计数。原版完成第一项工作后，硬件已发/已完成为 1/1，软件全局为 0/0，单环已完成为 1。[板级编译适配](../scripts/yoga_adreno_source.py) 在隔离目录生成源码，使用环自身的已发进度，同时保留软件完成时的活动任务检查。三个上游源文件均校验 SHA-256。
3. [发布器](https://github.com/UniXNU/Adreno740/blob/fabdf173f4de125f4e5d09c961539658694e95f6/NativeAdrenoPublish.cpp#L386-L411) 会在处理导入缓冲期间释放锁。测试中硬件进度已到 2，软件仍为 0，随后依次到 1、2。[读取条件](../scripts/yoga-retirement.patch) 要求配对 XR10 路径的两个进度都达到首次取得的目标。硬件先完成时，只用 200 µs 计时器异步复核，避免重复触发同一个硬件完成中断。恢复代次或故障代次变化后保留原画面，交给原有队列取消该请求。全局进度可能包含无关进程的工作，仍需评估等待成本。

## 显示资源与回退

[板级约束](yoga-dpu-dp3.md) 说明所需的电源、时钟、eDP、CTL0、双 VIG 与显示域映射。[PanelSession](../package/yoga-display/YogaPanelSession.h) 只接收实际资源所有者的交接。当前没有已取得上述权限并调用 `bindPanel` 的服务，现有系统会留在 GOP。单纯启用编译开关不能获得这些资源。

具备交接后，[提交队列](../package/yoga-display/YogaScanoutRing.h) 在三个 21,667,840 字节的私有缓冲中排除当前和上一帧，将已同步的 XR10 转成线性 BGRA8888。共需约 62 MiB 的独立像素存储，另保留固件缓冲。每次换帧只改两个源地址并提交 CTL0，等待帧号前进、刷新完成和两个地址一致。[完成处理](../package/yoga-display/YogaNativeFlip.inc) 绑定请求序号、注册代次及电源代次。50 ms 进入排空，100 ms 截止或授权失效时保留仍可能被扫描的缓冲。只有固件缓冲再次锁存才能重试 GOP。没有直接扫描 IOSurface、改变刷新率或启用 90 Hz。

## 离线复现

使用 AArch64 Linux、Clang、LLVM、QEMU 用户态及已缓存的 Rust 依赖。沿用 [固定源版本](yoga-130-review.md) 的 `S`（Snapintosh 源根）、`U`（国光 native-display）、`G`（GopFramebuffer Git 检出）和 `n`（NativeMetal 源根）。`m/gpu-review-kits` 包含 AdrenoPM4 `282606b528b2595bc4274ea7490b62b323f35a5f` 与 ArmSmmu4K `83969cd874503e65997ff7639f7dcf3d0a92cd17`。若框架已备齐两个 kit，可省略 `--kits`。

```sh
python3 -B tests/yoga-driver-review.py ../../UniXNU "$S" "$U" "$G" "$n" --layout-git git.exe --kits "$m/gpu-review-kits"
SANITIZE=1 python3 -B tests/yoga-adreno-retire.py ../../UniXNU --kits "$m/gpu-review-kits" --original
SANITIZE=1 python3 -B tests/yoga-adreno-retire.py ../../UniXNU --kits "$m/gpu-review-kits"
```

第一条跑四组功能检查。后两条是保留的严格泄漏检查，测试程序退出时两边均返回失败。原版和修改版各报告 644 笔、2,621,832 字节仍分配，按类型、字节数、数量和分配栈前三帧分组得到相同的 62 组。主矩阵中的 `--compare-fixture` 验证相同的已知结果并单列 `KNOWN LEAK`，任何新增、消失或改变的分组都会让对照失败。该结果尚不能确定实机的内存生命周期。

- 键盘通过 1,248 项供体检查、17 个 owner 场景和 553 处拒绝后无继续访问验证。传输对象已按 arm64e 编译。IOKit 事件源的测试使用主机替身。
- 显示通过 45 处提交和 41 处锁存时撤销的检查。普通内存上的双 VIG、两轮三缓冲、计时器失败、旧回调、同地址新请求、休眠、时钟冻结及恢复顺序在 ASan/UBSan 和 QEMU 用户态校验。arm64e 独立链接确认注册状态与换帧队列各只有一份。
- GPU 运行固定提交的真实任务队列、PM4 发包、两个 IOSurface 导入片段和 29 个筛选的 Rust 测试。54 个 SYSMEM 和 9 个 GMEM 组合通过，覆盖 X1-85、A740、A750 及三种屏障设置。QEMU 重放使用 AArch64 用户态和替身硬件。独立扩展测试里 [上轮的两处上游断言](yoga-130-review.md) 仍需单独处理。
- 未触发 Actions。完整 macOS IOKit、内核与插件的目标编译、链接、包内来源和加载检查还没有做。配对构建才使用新的显示读取门槛，普通配置没有新增该导入。

## 下一次硬件验收前

1. 在真实 SoC 资源服务中核实 GPIO67 路由与显示域所有权。预期当前配置 `ykb_irq=0/0/0/0`、`fb_flip=0/0/0/0/0`，此时不能拿轮询和 GOP 结果验收原生路径。
2. 在正式构建中检查 `yoga_adreno_retirement` 定义和调用配对、`YogaB3A8.h` 进入插件构建、IOKit 新导入解析与原 ABI 检查。构建成功后再安排真机。
3. 同一轮依次测试无按键下的窗口出现与消失、单击方向键后松开、连续输入、长按与松开、触板滚动中松键、拖动窗口。按区间对照下表的增量，保留键盘、显示、GPU 各自的结果。不得从单个计数推断刷新率或判定闪白消失。

| 字段 | 顺序和判据 |
| --- | --- |
| `ykb_irq` | 状态 / 唤醒 / 中断处理中收到的报告 / 回退。0 轮询，1 活跃，2 注册失败，3 撤销，4 空唤醒过多，5 漏唤醒，6 停止。结合 `ykb_down`、`ykb_up` 和 `ykb_hold` 核对释放 |
| `gpu_sw` | 查询不可用 / 硬件先完成 / 恢复或故障代次变化。前两项为查询次数，不能当作损坏帧数 |
| `fb_flip` | 原生队列安装 / 提交 / 锁存确认 / 恢复 GOP / 受阻。结合 `fb_dp3` 的真实硬件采样、`fb_wash` 与原始影子变化，分别判断画面、输出路径与频率 |
