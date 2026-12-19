# Yoga Slim 7x 83ED 驱动审查与离线复现

基线为 [Stage1 #130](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50486640737)，设备提交 `2438f435fc2202c5f31c13b6185d2482ade2ee9d`，26C5035r。本文把原机基线与新代码分开。新代码未进行整机链接、打包、部署或上机。Hardware: NOT RUN。

## 哪些结论能从实机日志得出

外置数据卷的日志在本地只读复制后核对。运行 `python3 tools/read-yoga-boot-log.py kernel-boot-log.bin`。相对上轮末尾 seq 3133 前进到 3198，保留 64 个有效槽，最后为 227.917 s，无 CRC 错误、分段重置或 panic。环形区没有保存每一个物理事件。仓库只记录聚合证据。

| 现象 | 基线证据 | 结论边界 |
| --- | --- | --- |
| 松键异常 | `ykb_state=32`，18 帧，6 次按下、5 次释放。约 184.96 s 起末次状态持续 42.961 s，后续还有 4 帧。末 14 秒轮询仍增加 6691 次 | 软件有未配对的按下，无法从计数反推物理按住的时间。服务未整体停摆 |
| 读命令前撤回 | `ykb_cancel_stage=1275/428/531`，总计 2234。`ykb_sync=3/0/3/0`，末次 `ykb_hold=1/42961/42961/1` | 三次 GET_REPORT 无有效结果。高 16 位的 1 对应 `YOGA_QUERY_EMPTY`，仅指最后一次回复长度为 0、2 或 65535。无法确定某一次撤回就是丢失的松键 |
| 触控板 | 353 个滚动事件。两个有滚动的相邻观测区间共 4.015 s，134 次复制、121 次画面变化 | 用户已确认双指滚动和拖动。约 30.14 次变化/秒只描述该样本窗口 |
| 闪白及破损 | 2003 次通过、复制并退休。2002 次影子帧亮度分类，亮度升高 12 次，回落 10 次。按键首次出现前 0/426，已释放 0/234，短按状态 3/115，长按状态 9/1227 | 采样点在输出之前，说明源帧也有大范围亮度变化。采样既不能区分正常窗口动画和坏帧，也不能证明重复按键造成闪白。没有像素或按键内容记录 |
| 拖动 | `gpu_us` 累计等待 15,940,850 µs，`fb_us` 累计 28,597,984 µs。平均约 7.96 ms 等待、14.28 ms 验证到复制完成。映射、缓存维护、复制约 0.07、3.35、1.42 ms | 等待和各子区间包含在端到端时间中，不能相加。软件 60/16、复制完成和真实面板锁存是三种不同信号 |
| 内存与数据 | 额外接入 5,701,120 个 4 KiB 页，拒绝 0。`mem_actual=max_mem=31941722112` 字节即 29.748 GiB。Data 短写、根存储和 RAM 错误计数均为 0 | 保留内存布局。该样本无 Data 写满证据。外置 System、临时 RAM Data 和跨启动持久化分别验收 |

## 哪些代码值得沿用，哪些需要替换

对基线 226 个跟踪路径按组件、行数和构建引用盘点，重点复查输入、渲染、呈现、存储与集成路径。没有逐行审计每份第三方依赖。以下顺序同时考虑用户影响和能否缩小不确定性。

### 1. 键盘与共享 I²C

保留单一 QUP0 所有者、固定板级描述、真实 HID 描述符验证、普通 HID/PTP 解析和触板事件发布。沿用 [国光的同型号输入参考](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-input) 的协议经验，运行锁定的 Snapintosh 开源供体测试。控制器和端点资源仍由当前平台验证，触板与键盘不能分别抢占 QUP0。

- `YogaSharedPoll.h` 原先把按下后的快速准备限制在 256 轮。现在有实际按下状态时保留准备路径，修饰键和组合键同样处理。触板事务期间到达的键盘请求使用未消耗的键盘槽，在同次回调尾部再检查一次。错误或无效帧不会变成无界重试。
- `YogaQup0KeyboardNative.h::launchKeyboardRead` 与 `ScopedGeniHidTransport.c` 合并相邻的重复预检，启动前检查资源、时钟和电平，提交 CMD0 前再次检查。旧 GPIO 值不授权新事务。撤回、拒绝、空回复和真实全释放分开处理。
- `YogaUsbTransport.cpp` 中输入启动与日志区有效性解耦。未启用 `ykb` 时不会因日志缺失增加探测。#130 日志正常，此缺陷只解释另一个启动条件。

**退出条件**：43 s 持键、三次空回复后真实释放、触板并发和 557 个拒绝点通过主机验证。模型中已准备路径第一次有效低电平到命令的普通读取从 26 减到 14，不代表实际时延缩短同样比例。长按增加只读复核成本，冷态窄脉冲仍可能丢失。若真实按键的按下/释放仍不配对，优先接入板级 GPIO67 低电平事件源并在同一 workloop 排空。先确认服务注册、中断归属、屏蔽与复启、撤销后无访问，再退掉常态轮询。控制器 IRQ405 不能替代端点 GPIO。禁止根据超时推测松键。

### 2. GPU 生产者与显示消费者分开修

**GPU**。采用 [NativeMetal 82c2454f](https://github.com/UniXNU/NativeMetal/tree/82c2454f2289ec37954a408a5d9f8cbb690046c2) 的初始化排序、堆别名和 SYSMEM 同步实现，减少本地替换块。保留 X1-85 和 26C5035r 的适配。拒绝当前不支持的移动端 DPU 压缩布局，避免当作线性内存。保留系统日志并删除渲染线程每次报错向共享缓存目录追加明文文件的代码。硬件队列、命令成功与合成结果正确需各自证明。

仍需核对 `tools/build-yoga-gpu-addon-ci.py` 中格式 552/553 的 FP16 兼容映射。#130 的 11,776 字节行距符合 2944 × 4，无法据此推断系统具体请求了哪个格式。先验证四字符码、平面数、每平面尺寸/步长、分配范围和实际视图，再动格式转换。不能把不支持的压缩、混合或色彩空间直接当作普通 BGRA。

**呈现**。#130 的 5 个助手和调用线程直接分块写正在扫描的唯一 GOP 缓冲，23 个区带可以乱序变更，完成后检查来不及撤销。拆为 `package/yoga-display/YogaXr10Frame.h` 的帧准备与 `YogaXr10Transfer.inc` 的生命周期管理。紧密 XR10 路径的并行线程仅访问普通内存。每 16 像素一个变化位，额外 42,320 字节。所有线程返回后比较 161 个采样点，核对请求、代次和电源，最后由一个写入者顺序提交。失败作废整份影子，不能使用过期请求完成回调。分配不足或非标准行距走标量后备。采样无法覆盖每个像素，生产者栅栏仍不可省。单缓冲在提交期间无法回滚，仍可能撕裂。

**退出条件**：不继续靠线程数或软件定时器追 90 Hz。优先分清坏帧先出现在生产缓冲还是扫描输出。在相同窗口操作中对齐渲染完成、源帧异常、提交、硬件锁存以及后继帧释放。只保留统计与序号。若源已异常，查 IOSurface 视图、堆复用和 GPU 同步。若源稳定而屏幕异常，查平面、缓存和扫描时序。两路同时存在时应分别处理。

### 3. 原生显示缺的实际接口

当前 DarwinBoot 提供固件画面和 GOP 范围。`board.toml` 的 `sm8750` 来源是兼容脚手架，不提供 Hamoa 的 MDSS 交接。不能从同平台其他机型沿用物理地址和电源投票。参照 [Hamoa SoC 描述](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/hamoa.dtsi) 和 [83ED 接线](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts)。Linux 提供资源关系和顺序参考，不能把内核框架、授权状态或不同许可的实现直接拷进设备包。

1. 板级先取得 MDSS 电源、时钟、eDP PHY、DP3、显示 IOMMU 与中断的明确所有权，验证固件留下的工作模式和撤销时序。当前 [DP3 读取接口](yoga-dpu-dp3.md) 只能由持有者提供。新增 `YogaDp3Monitor.h` 从生产呈现回调采集分代计数，撤销或停钟即丢弃跨代差值。当前缺提供者时预期 `fb_dp3=0/0/0/0/0`，不触碰寄存器。
2. [国光显示参考](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6/tools/stage1-kc/native-display) 的活动行、硬件帧计数与 VBlank 顺序值得复用。其初始化包含寄存器写，必须由已取得显示资源的驱动处理。采到硬件边界仍不能证明某块缓冲已经锁存。
3. [上游 direct 路径](https://github.com/UniXNU/GopFramebuffer/commit/8bb92fc1e1704e56be1f21cc49e606846bc11f9b) 依赖平台 DPU 映射和状态。[NativeMetal 对应条件](https://github.com/UniXNU/NativeMetal/blob/82c2454f2289ec37954a408a5d9f8cbb690046c2/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L39349-L39379) 面向单平面 BGRA8 或特定压缩布局。本板为双平面 `b3a8`，固定 Adreno740 缺配套 DPUQ。单改开关会缺少显示侧地址和旧帧释放证明。
4. 先在已知模式用独立的可扫描缓冲验证两帧交替。显示 SMMU 映射只覆盖验证后的平面。生产者栅栏完成才提交，收到对应帧锁存后才释放前一帧。遇到撤销、超时或休眠必须先停止取数并确认资源归还，才能退回固件输出。尺寸、步长、颜色和布局匹配后再试 IOSurface 直扫。硬件模式、锁存节奏与实际送帧达到目标后才评估 90 Hz。

### 4. 构建、存储和其余外设

| 位置 | 处理与取舍 |
| --- | --- |
| `scripts/build-yoga-display.py` | #130 用 21 处 `body = once` 动态拼驱动。改为固定上游 SHA-256、在临时目录按顺序应用可审查的补丁，测试和构建共用 `yoga_display_source.py`。保留原有 profile 限制。还需把 sheng 编译配方和 ABI 检查拆成稳定入口 |
| `package/yoga-usb` | 基线 34 个文件约 9024 行，把存储、日志、输入启动、GPU 和显示绑在一起。已拆出呈现逻辑，解除日志与输入启动依赖。接着应拆分 `YogaAdrenoRuntime.cpp`、`YogaGpuBringup.h` 的电源、命令队列和缓冲管理。依照 [UniXNU 驱动组织约定](https://unixnu.com/porting/drivers) 保留板级接线，组件独立测试 |
| `YogaBootLog.cpp`、`usb_msc.c` | 区分 CRC 无效和无法读槽。无法读取时停写，避免覆盖未知有效记录。BOT 仍有待完成的传输时拒绝重用缓冲、标签和队列。真实端点停顿与完整控制器恢复另需验证 |
| `tools/deploy-usb-root.ps1` | 同版本重复使用目录时，若切换菜单前覆盖载荷又中断，旧菜单未必能回退。建议后续采用唯一目录、读回校验、最后切换并保留一份可用旧包。本轮未改部署逻辑 |
| 无线、相机、蓝牙与音频 | 优先使用现有 Ath12kWifi、QcaBluetooth 的通用层和板级时钟/供电配置。`tests/yoga-wifi-pci.c`、`package/yoga-camera/YogaFrontFrame.c` 和蓝牙配置只证明已有复用入口。摄像头与 AudioReach 还需要板级路由、实际采集及播放证据。USB 根盘可用不能代替所有端口的枚举证明 |

## 复现和已知失败

被测设备仓库代码提交为 `54d12a1b87ed3640f18a37832f366002ed8bed92`。在 AArch64 Linux 使用 Clang、llvm-ar、QEMU 用户态、Python 3、Rust/Cargo 和已有离线依赖。依次提供框架、Snapintosh 开源仓库、国光 `native-display` 目录、GopFramebuffer 和 NativeMetal 源码目录。WSL 访问 Windows worktree 需要 `--layout-git git.exe`，纯 Linux 使用默认 git。

| 输入 | 固定版本 |
| --- | --- |
| UniXNU | `6f346bb4616a5e04e97f7d8fbc5d6a301fb2e7f4` |
| Adreno740 | `fabdf173f4de125f4e5d09c961539658694e95f6` |
| Snapintosh | `a33e9de7dcdf7f6b5615c5b37a60a2cfacfb90a8` |
| sqlsec/Snapdragon-Hackintosh | `b7eb8dd7dd46efda09a0c7af4ad4fec116ba17b6` |
| GopFramebuffer | `2bb3503f0d6206a14011abe5104448e82700f19d` |
| NativeMetal | `82c2454f2289ec37954a408a5d9f8cbb690046c2` |

```sh
python3 -B tests/yoga-driver-review.py ../../UniXNU "$S" "$U" "$G" "$n" --layout-git git.exe
python3 -B ../../UniXNU/scripts/porting-record.py check --device .
```

- 供体 1248 项，43 s 持键、触板事务中到达的松键、557 次拒绝后无继续访问，arm64e 适配器与五个供体对象。DP3 检查 18 类无效授权、21 个读故障及独立 arm64e 链接。XR10 走 ASan/UBSan 与 AArch64 用户态 QEMU，也验证取消、挂起、换头、定时器失败与 500 轮工作池回收。USB 覆盖日志不可读和未完成 DMA。
- GPU 检查 20 个方法、8 个能力标志、28 个结构体和 89 个偏移，筛选的 21 个 Rust 用例与 24 个 SYSMEM 组合通过。另用 Rust 1.92 做 Darwin 目标 `cargo check --target aarch64-apple-darwin -p native-metal-v2-ffi --locked --offline --release`。未替代 macOS 的 Objective-C++ 编译与链接。
- 扩展运行发现两处失败。Rust 的 40 项测试中 `wait_spin_budget_timeout_and_status_page_guards` 校验 45 µs 而源码为 15 µs。非默认 `NATIVE_METAL_SPLIT_ALL_BARRIERS=1` 触发 `pm4_a740_test.cpp:8158` 的断言。保留测试和默认开关，不据此宣称上游全量通过。

### 复制开销的可复测对照

```sh
D=$(mktemp -d)
git show 2438f435fc2202c5f31c13b6185d2482ade2ee9d:package/yoga-usb/YogaXr10Scanout.h > "$D/yoga-130.h"
clang++ -std=c++17 -Ipackage/yoga-usb -Wall -Wextra -Werror -O2 -mgeneral-regs-only -pthread \
  -DYOGA_COMPARE_130 -I"$D" tests/yoga-flush-pool.cpp -o "$D/ab"
"$D/ab"
```

WSL ARM64 原生普通内存，2944 × 1840，五个辅助线程，两实现交替运行，预热三轮后各取 61 次。表中为微秒 p50 / p95。循环内定期核对整屏像素。此处没有设备写入、真实缓存维护或显示控制器。

| 变化行数 | #130 | 顺序提交 |
| ---: | ---: | ---: |
| 0 | 525 / 605 | 475 / 582 |
| 1 | 519 / 664 | 486 / 573 |
| 120 | 593 / 677 | 678 / 744 |
| 920 | 1004 / 1102 | 1735 / 1856 |
| 1840 | 1444 / 1514 | 2926 / 3053 |

顺序提交在大范围变化时回退明显。这是一条用于隔离写序问题的实验路径，不能据此升级默认发布版。需要同时检验可见破损和拖动时延，再决定是否保留。
