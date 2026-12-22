# Yoga 83ED · #145 实机基线与 #146 验收

[Stage 1 #145](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/50862675459) 对应 `a721996373c6dda44db4aa90b504db4034b82f9d`。外接盘快照 CRC 通过，`seq=3968 panic=0`，此前为 3889。机主确认电量和图标恢复、关机能断电，滑动改善，未测扩展坞。本次快照没有末尾 PSCI 事件，不能据此判定具体断电调用。#146 Hardware: NOT RUN。

## 运行数据

```text
fb_cb4=3/6001/0/0/0/0 fb_repeat=359 xr10_copies=0 fb_irq=2/30209/0/30207/0/11301/5647/0
fb_bl=2/1024/2047/0/0 batt=8/98/1/0/63
gpu_dcvs=95/0/429/1250000/1250000/2095/0 gpu_tm=128/8160/429/0/30002/0
gpu_submit=14509/0/14518/0/8214 gpu_fence=3/14518/14518/14518/14511/0/0
gpu_hw=0/14516/0/0/0/0/0 gpu_recovery=0/0/0/0/0/0/0/0
ykb_tlmm=9730/0/0/0 ykb_arm=0/0/9731/9731/195 ykb_irq=1/9730/38/0
ykb_frames=166 ykb_cancel=88 ykb_filtered=8 ykb_down=30 ykb_up=30
ytp_frames=8318 ytp_evt=10/3/13719/5821/0
ss0_mouse=7/0/0/4/0/0/0/0 ss0_dma=0/10/73/3/2147488800/0/823296/39
```

- 78 条有效心跳中，GPU 的 300 MHz 请求有 41 条，1.25 GHz 有 6 条。30,002 次温度采样全部有效。硬件计数 90.104 Hz。可比较区间中最快一次为 8.015 秒内新锁存 533 帧，约 66.5 FPS。重复帧和静止桌面不产生新锁存。未获得分簇 CPU 实测频率基线。
- TLMM 真实中断无回退。轮询最大空隙 4,985 µs，最长单次执行 4,398 µs。唤醒数不能当作击键数。主机复现了冷路径两个 GPIO 采样点之间的短脉冲撤回。重新按微秒扣除实际服务耗时，窄脉冲后 250 µs 复查，保留释放确认。只对新按下的普通键触发点按抑制。三指报告存在，原生桌面切换仍缺少多点手势发布。
- 调光 78 条记录都在初始值，未看到一次实际提交或 AUX 错误。对照 [X1EBacklight](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-display/X1EBacklight.h) 增加独立子服务及 IOMFB gated 和 swap 回调。固定版槽位匹配，swap 内部字段来自 26C60，仍需 26C5035r 实机证实。
- 扩展坞本轮未接。SS0 在 DMA 自检已有读回错误，本轮不改 SS0。

## #146 调频及无线

1. 按 [SCMI PERF](https://github.com/torvalds/linux/blob/master/drivers/firmware/arm_scmi/perf.c) 枚举三簇固件档位，独立线程按 AMU 忙碌度分档，保留热降档、确认回读和故障停止。固件通信异常后可能保持上一笔已确认的投票。GPU 平滑短时低谷，延长中档响应窗口，保持快速升档、80 ms 空闲回落和过热限频。用 `cpu_opp` 查请求与回读，用 `gpu_opp` 查 11 个 HFI 确认档的累计毫秒数。后者不测 PLL。
2. 固定 [Ath12kWifi](https://github.com/UniXNU/Ath12kWifi/tree/61c3fac122ccfdc54c4adc70eae93c545918928c) 及 [83ED 适配](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/c0d3d987/tools/stage1-kc/native-wifi)。只访问 PCIe4 的 WCN7850。arm_vm_init 预留 DMA32 并排除显示、系统与引导器区间。en0 连接原生 Apple80211 和独立编译的 MHI、QRTR、mac80211、cfg80211。签名的 wpa_supplicant 使用特权控制端点，包内无网络凭据。未启用 AWDL。
3. 采用 [国光 UART14 FIFO](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/c0d3d987/tools/stage1-kc/native-bt) 及 [QcaBluetooth 的启动接口](https://github.com/UniXNU/QcaBluetooth/tree/a47409377c4f150fa8a92e5c6199a1c9bb376e2b)。经 H4 和 /dev/cu.BLTH 连接原生蓝牙栈。通过仅当前内核选择的只读联合挂载提供签名的 Wireless/BlueTool，不更改系统分区或 Apple 二进制。只有启动与初始化收到真实控制器回执才报告成功。控制器特定命令、系统配对、跨重启重连仍需验证。
4. 五份 linux-firmware 输入仅在本地合入已校验的 NGPUADD2，内核按名称、大小和 SHA-256 接收。原 CI ZIP、启动管理器和 TrustCache 保持不变。用 `package/yoga-wireless/pack-firmware.py --firmware DIR --input CI_ADDON --output PRIVATE_ADDON` 在仓库外生成部署副本。原始文件和部署副本摘要分别记录。所有无线启动均不增加 boot-args。

## 图形补充验证

- #150 已打通内核和无线组件构建。后续的图形补丁保留 #145 的图标路径、原始 IB 段尾和 90 Hz CB4。黑色胶囊保留。
- 复用堆纹理时，计划器漏传位 3，两个颜色写入之间可只留等待。通过真实 Rust 资源提示和 PM4 指令检查颜色缓存清理与失效，不改普通纹理和缓冲区。并行编码器的六种绑定改为在录制时保存 LOD 边界和偏移，按顺序回放。
- 针对 24d15979 的取样坐标折叠，单精度下 256 加 0.99999 会舍入为 257，提前删去加法会取上一行。截取修复前后实际优化器表达式，用模拟的标量 IR 和交替灰白行测试 131,064 个输入，原有 45,821 个差异，修改后为零。该用例刻意覆盖临界值，不能推断 UI 错行概率。切换到 yib3 缓存键。
- 用 python3 -B tests/yoga-metal-heap.py "$n" --frontend-only、tests/yoga-sampler-lod.py 和 tests/yoga-pm4-sysmem.py 在固定源码上复测。比较同一背景下 Search 聚焦和失焦、顶栏静止和滚动。gpu_plugin 的 WindowServer 掩码从 1 起编号。24 为堆纹理颜色依赖，25 为重放后描述符变化，26 为编译或载入保留加法的着色器。前两项随周期提交上报。命中无法定位具体控件，缺位也不能排除漏报。Hardware: NOT RUN。

## 实机步骤

快速连续打字、短按与长按，测试双指滚动和打字后点按。拖动亮度滑块并观察面板。连续滚动窗口后静置。打开 Wi-Fi 选网并测试连接，打开蓝牙扫描并尝试配对，再关机。保留新快照，用 `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin` 查看 `ykb_lat`、`fb_blin`、`fb_bl`、`cpu_opp`、`gpu_opp`、`wlan` 和 `bt`。固件 mask 全部就绪为 31，WLAN 阶段 7 表示站点连接，BT 阶段 9 表示 H4 就绪。两者都要另验实际使用。
