# Yoga 83ED 的 NativeMetal 提交与显示交接

目标系统为 macOS 27.3 26C5035r。硬件验证状态为 `Hardware: NOT RUN`。
[第 135 轮记录](yoga-135-review.md)中，原生换帧确认 0 次，XR10 复制 1691 次。
机主汇总的 `xr10_unstable` 比例约为 21.8%。这个计数包含复制期间内容变化和生产者复核失败，
单凭它无法定位具体命令缓冲区。零拷贝会改变复制次数，后续须结合成功锁存数、重试原因和相同操作的画面比较。

## 固定输入与四项对照

[构建脚本](../tools/build-yoga-gpu-addon-ci.py)和[链接回执检查](../tests/yoga-native-link.py)
共同锁定 [NativeMetal 24d15979cf47](https://github.com/UniXNU/NativeMetal/tree/24d15979cf470f90b312c2c5db42f41a80638e0b)。
相对 `cb6ca421` 包含 [#87](https://github.com/UniXNU/NativeMetal/pull/87) 的开放渲染通道保留、活动编码器同步，
以及 [#88](https://github.com/UniXNU/NativeMetal/pull/88) 的 RAII 清理，适配禁用 Objective-C 异常的构建。
对照 [sqlsec 的 b7eb8dd7 到 f3b09b64](https://github.com/sqlsec/Snapdragon-Hackintosh/compare/b7eb8dd7...f3b09b6423285ada8f43e8861f366564e156e82c)，按当前代码路径逐项核验。

| 参考提交 | 对照结果与本轮处理 |
| --- | --- |
| [3ac232e3](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/3ac232e3de24ac8c982eaaa5b28938031fdba557) | NativeMetal 的 `cpp/pm4-a740/src/sysmem_3d.cpp` 已在完整和快速两条路径下写 `GRAS_CL_ARRAY_SIZE`。上限为层数减一，最大 2047，未指定或单层时为零。增加实包解码测试，检查多层之后的单层绘制是否清除旧值。 |
| [f22a67cb](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/f22a67cb653c86ba1e45dcdea689a32fc0e01817) | 固定版本缺少相邻写入和通知的交接。在 `patch_yoga_handoff` 移植并适配合并提交入口，排序逻辑见 [YogaMetalOrder.h](../package/yoga-metal/YogaMetalOrder.h)。保留 [MIT 许可](../package/yoga-metal/LICENSE.sqlsec)。 |
| [7a26f746](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/7a26f746f7d78172cfb4b53b8e44d5394c6e9878) | 固定版本的 `commitAndWaitUntilSubmitted` 已通过 `_submitDoneAtomic` 与 `_waitCond` 等到提交。公开的 `waitUntilScheduled` 继续遵循回调顺序。新增混合提交屏障复用前一条路径的条件变量和等待者计数。 |
| [f3b09b64](https://github.com/sqlsec/Snapdragon-Hackintosh/commit/f3b09b6423285ada8f43e8861f366564e156e82c) | [Photos 策略](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/f3b09b6423285ada8f43e8861f366564e156e82c/tools/stage4-native-metal/photos/Policy.hpp) 限定 26C60、Photos、Core Animation 及零平面 554 的形状。Yoga 的 26C5035r 使用双平面 b3a8。保留 [550/551 颜色平面和 R8 透明度](../package/yoga-metal/YogaB3A8.h)，拒绝把 552 至 555 导入 b3a8。保留 `supportsBGR10A2`、`supportsExtendedXR10Formats` 及 `isRGB10A2GammaSupported` 原来的 NO。目标 PM4 颜色写入为 BGR10A2 UNORM，码值 0 至 1023。按生产者已证实的编码选择显示转换，不能仅凭 XR10 名称套用 554 色阶。 |

## 何时允许交接

1. 在命令缓冲区锁内冻结有实际写入范围的直接 IOSurface 标志。单个提交队列的执行令牌串行保护 `AdjacentWriter`。只有成功提交、无 scheduled 回调、无分段、无事件依赖、无合并和无显式 shadow 同步的直接写入，才留下序号与实际 GPU fence。下一笔提交立即消费记录。只有序号连续且带 scheduled 回调的空批次才能等待这个 fence。失败、跨队列、跳号和回绕都不复用记录。
2. 先发布 `_submitDone`，再在内建串行回调队列上等待生产者的 `nm_v2_wait_fence`。实时回调执行器与自定义队列均不参与此等待。等待出错记录 `yoga_callback_fence` 和返回码，仍投递回调，设备完成进度由实际退役路径维护。回调数组已被取走但投递尚在进行时，禁止完成快路径越过它。上游 fence 等待默认上限为 60 秒，只影响该串行回调队列。
3. 普通直接写入沿用原来的调度等待。WindowServer 主线程的直接目标若同时带 shadow 或延迟 UBO，旧路径必须异步执行并跳过原有等待，显示端可能先捕获上一批的 fence。现在仅对已进入就绪队列的这一类缓冲区，在没有事件、分段、显式 present 或队列重入时等到驱动提交，最长 50 毫秒。等待时释放条件锁，不持有提交令牌。超时记录 `yoga_surface_submit_timeout`，不伪造回执。未进入就绪队列、超时和异步依赖的生产者仍需实机确认。
4. 提交完成只代表驱动已接收工作。显示端沿用 [硬件与软件完成检查](../scripts/yoga-retirement.patch)，核对 GPU 完成和缓存维护后的软件进度。[退役快照](../package/yoga-usb/YogaAdrenoRetirement.inc) 在同一把提交锁内捕获进度、恢复代次、故障代次及目标写入代次。[显示复核](../package/yoga-display/YogaCapture.inc) 发现同一目标被重写时撤销本次准备并重取目标，故障或恢复代次变化时取消失效请求。GPU 服务注册层无需重复等待。实际显示完成仍以显示控制器锁存为准。

## 离线复现

使用上述 NativeMetal 原始检出作为 `$metal`，
以 `2bb3503f0d6206a14011abe5104448e82700f19d` 的 GopFramebuffer 原始检出作为 `$gop`。
WSL 下将 `TMPDIR` 指向 D 盘临时目录。测试只修改临时副本。

```sh
python3 tests/yoga-native-link.py --self-test
python3 tests/yoga-pm4-sysmem.py "$metal"
python3 tests/yoga-metal-heap.py "$metal" --frontend-only
python3 tests/yoga-present-race.py "$metal" "$gop"
CXX=aarch64-linux-gnu-g++ python3 tests/yoga-present-race.py "$metal" "$gop" --qemu
YOGA_QEMU=qemu-aarch64 QEMU_LD_PREFIX=/usr/aarch64-linux-gnu \
  CXX='clang++ --target=aarch64-linux-gnu' python3 tests/yoga-metal-heap.py "$metal" --frontend-only
```

以上均在 x86 Windows 的 Ubuntu 24.04 WSL 通过。PM4 测试覆盖 X1-85、A740、A750 的默认、保守和强制拆分模式。
前两种还跑了上游 PM4 套件。回放从补丁后的 Objective-C++ 提取提交条件，检查混合缓冲区、连续通知、错误、间隔、回绕、可见性与代次变化。
前端 QEMU 测试采用 Clang 交叉编译，GCC 会将上游 `#import` 当作过时扩展并因 `-Werror` 退出。
回放没有执行完整的 Objective-C 回调、Rust 规划器、Apple SDK 链接或 WindowServer。链接回执自测不产生构建证明。

实机验收应把同一次启动的 `gpu_sw`、`gpu_guard`、`gpu_move`、`xr10_retry` 与换帧提交、锁存、回退次数对齐。
若 `gpu_move` 第一项持续增长，排查同一 IOSurface 被再次写入的队列和提交顺序。第二项增长查全局代次变化，第三项增长查未识别目标的全局提交进度。
若 `gpu_sw` 第二项持续增长，检查硬件已完成但软件缓存维护进度落后的时段。若锁存正常而画面颜色异常，核对实际像素格式和生产者码值范围。
两个 `yoga_*` 错误在 NativeMetal 的用户态日志中，CDC 不保证收录。
