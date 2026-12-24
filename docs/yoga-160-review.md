# Yoga 83ED · #161 本地审查

**实机基线为 [#160](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51352724187) 的 `c24ecf69`，快照 4912，55 个样本，panic=0。#161 尚未上机。** 本地构建回执、部署回执和跟踪分支一致。远端只读查询未能建立连接，未实时刷新远端状态。改动保留在工作区，未发布。

## 蓝牙

#160 固件完成 1112/40。两个任务的 print 均返回 0，原厂 bootout 和 bluetoothd kickstart 均返回 150，listener 两次 connection_invalid，未到 XPC peer 或 TTY 打开。print 成功只说明 launchd 能查到任务。

- 国光 [83ED 启动配置](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/config/unixnu.toml#L33) 配合 [CSR 补丁](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/patches/xnu-x1e/0016-x1e-preboot-mount-sip-and-vnodes.patch#L46-L56) 与 [安装顺序](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/docs/zh-CN/install.md#L388)。[UniXNU 的 QcaBluetooth 用户态构建](https://github.com/UniXNU/QcaBluetooth/blob/a47409377c4f150fa8a92e5c6199a1c9bb376e2b/tools/build-userland.py#L41-L81) 未证实这个 macOS 版本上的端口接管。
- 固定 XNU `ac9718fb` 的 `bsd/kern/kern_csr.c:189–228` 从 ARM ADT 的 `/chosen/asmb` 读入策略。#160 实包为 `lp-sip0=0, lp-sip1=1`。仅配对的原生 RAM 测试启动项把前者改为 2，后者沿用 1，对应这两项合成的 `0x802`。普通配置不变。DarwinBoot 传递 ADT，无须写 NVRAM 的 `csr-active-config`，也未改 XNU、AMFI、Apple 二进制或签名校验。
- **审查重点**　新增 `CSR_ALLOW_UNRESTRICTED_FS` 会放宽[整个测试系统的 SIP 文件系统保护](https://support.apple.com/guide/security-pdf/system-integrity-protection-secb7ea06b49/1/web/1)，范围覆盖本次启动内所有进程。此更改尚未部署。[150 与 SIP 拒绝一致](https://github.com/usnistgov/macos_security/issues/594)，尚无本机证据证明这一位足以放行 26C5035r 的两次操作。
- **复审结论**　仅凭 `lp-sip0=2` 不能断言两个服务操作都会通过。用固定版 XNU 的 `csr_bootstrap` 与 `csr_check` 编译主机夹具，模拟普通 ARM 启动。输入 (2,1) 与国光 (2050,1) 均得到 `0x802`，仅给 (2,0) 得到 `0x2`。两套 (sip0,1) 的文件系统检查均返回 0，NVRAM、TASK_FOR_PID、APPLE_INTERNAL 单项均返回 EPERM。0016 只合并给定掩码，并明确排除 APPLE_INTERNAL。[Apple 已发布的 launchd](https://github.com/apple-oss-distributions/launchd/tags) 缺少 26C5035r 的两个服务检查点。国光安装说明按 plist 路径卸载且丢弃该步标准错误，无法证明按标签卸载与重启服务的各自掩码。本次没有扩大权限。
- 自动加载的只有无线包中蓝牙启动器 `.start.plist`。H4 就绪且确认原厂任务退出后，才从 `/Library/UniXNUWireless` 注册声明 [MachServices](https://developer.apple.com/documentation/xpc/xpc_connection_mach_service_listener) 的常驻任务。监听后 3 秒仍无脚本或 TTY 才尝试重启 bluetoothd。原厂仍在时保留原始错误，不争用端口。

## Wi-Fi

#160 在约 73 秒已有 22 个 BSS，最终 3 轮底层扫描、21 个 BSS。GET19 读 39 次且末次为 ON，wire_sets=1，scan_sets=result_reads=0。GET353 到约 160 秒才出现一次 102。[同版参考机](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/docs/drivers/wifi-menu.md#L251-L275) 同样报 102 时仍有 57 次扫描、969 行结果。

- [GET353 查询当前 NSS](https://github.com/OpenIntelWireless/itlwm/blob/53c51c2cdd6e4b69beb91f310d74c53422b0f8bd/AirportItlwm/AirportSTAIOCTL.cpp#L448-L455)。补齐标量和结构体，读取当前 TX 空间流，未关联或无采样时返回 0。
- 对照[国光的父控制器](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage1-kc/native-display/X1EEthernet.cpp#L682-L712)、Piano 的[初始接口状态](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/package/PianoWifi/PianoWifi80211.h#L354-L379)和[子接口对照分支](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/package/PianoWifi/PianoWifi80211.h#L1096-L1141)，在发布 en0 前补齐 IO80211Interface、主接口、前缀、用户客户端和初始 IFF_UP，用户随后仍可关闭 Wi-Fi。
- 每个新 airportd 首次成功 GET19 后[重播就绪](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/package/PianoWifi/PianoWifi80211.h#L745-L758)。后台更新发事件 15，主动请求在结果可读后发 10。[参考事件顺序](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/package/PianoWifi/PianoWifi80211.h#L988-L1003)。现有日志缺少 CoreWiFi 采纳状态，不能证明哪一个前置条件单独造成 0 扫描。

## 图形对照

#160 有 3562 次 CB4 翻页，异步退役 3627/3633，阻塞提交 6 次。默认保留 7b8620cb 的缓存与图形行为。提交、DPU、图标、输入、调光、电池、断电逻辑和临时测试账号均未修改。尚未复现实拍长横纹的最终错误像素，未强制切换全局渲染路径。

在相同壁纸和窗口位置各录一张对照，先测默认图标、Dock 和侧栏。每次只用一条 `sudo /var/ab 参数`，后一条覆盖前一条。

| 参数 | 实际范围 | 观察方法 |
|---|---|---|
| `s` / `g` | 保留原 WindowServer 30 秒 SYSMEM / GMEM 对照 | 仅作用于能切换的单采样 pass |
| `u` | 现有 WindowServer 的新私有单 mip RT，30 秒内尝试 UBWC 转 TILE6_3 | 等 1 秒再新建或缩放窗口，查看 ubwc_skipped |
| `t` | 30 秒内新写入的匹配 TILE6_3 描述符副本清 TILE_ALL | 查看 tile_all_cleared，持久槽与缓存不改 |
| `ut` | 在同一 30 秒窗口叠加两项 | ut_both_hit 只证明同一窗口两项命中，无法绑定到同一纹理或 draw |
| `b` | Tier1、关闭 Metal3。所选应用原有 Apple3/4 已关闭 | 60 秒内全新启动测试应用 |
| `e` / `f` | 早前导 / fine 导数并停用对应的 shuffle 替换 | 各自退出后重新启动，避免沿用进程 |
| `c` / `bc` | e+f / b+e+f | 同上 |
| `m` / `bcm` | 单测[国光四项 IR3 优化](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage4-native-metal/patches/mesa-85fda3b-x1e-ir3.patch) / 叠加全部应用侧实验 | 涵盖子组归约、整数乘法、SSBO 偏移和前导槽去重。mesa_entered 仅表示走到编译入口 |
| `we` / `wf` / `wc` / `wm` | 新 WindowServer 独立测试 e / f / c / m | 60 秒内注销重登，核对 ws_e_selected、ws_f_selected 或 ws_mesa_selected |
| `wb` / `wbc` / `wbcm` | 新 WindowServer 改报 Tier1、关闭 Metal3 和 Apple4，后两档叠加 c 或 c+m | 保留 Apple3 避免重新引入周期性等待，核对 ws_tier1_reported、ws_apple4_suppressed |
| `a` | 清除请求 | 重新打开测试应用恢复默认，已分配资源沿用原布局直到释放 |

应用侧仅对新启动的 System Settings、KeyboardSetupAssistant、Calculator 和 TextEdit 采样一次。60 秒为启动窗口，选项保持到进程结束。带 w 前缀只作用于 WindowServer。示例为 `sudo /var/ab wf`，随即注销重登。判据是新进程首次初始化 Metal 时文件未满 60 秒。若注销沿用旧进程则未切档。超时或 `sudo /var/ab a` 后下一次初始化恢复默认，已运行的进程保留原能力，恢复时需再注销重登。缺文件保持原缓存键。WindowServer 的独立标签与应用侧及默认键隔离。看 `adreno.experiments` 区分请求与实际路径，标志为全程累计。若沙盒拒绝读配置，可见 ws_denied、app_denied 或 route_config_denied。

## 现场验收

1. 在默认模式打开 Wi-Fi，等待列表并尝试连接。打开蓝牙搜索附近设备。核对亮度、电池、键盘、图标、拖动和手动关机。
2. 操作后 3 分钟内运行 `sudo /var/diag`。保留 CSR 和错误 150 原文、三个任务关键状态，以及五个进程最近 3 分钟内最后 150 条匹配日志，导出到 `/Volumes/UNIXNU_DATA/yoga-diag.txt`。密码类赋值会遮蔽，原文可能包含网络名、设备地址或路径，留在本地。若本次系统没有挂载对应 exFAT 卷，拍下终端摘要，RAM 文件会在关机后消失。等待至少一次日志心跳，`diag_bits` 保留最近一次 24 位摘要。
3. 核对 `wlan_menu`、系统采用 en0、`scan_sets/result_reads/records` 和联网。蓝牙需原厂退出、板端运行、出现 XPC peer、TTY 打开及 HCI 扫描结果。任务可见或开关变蓝不足以判定成功。

## 离线验证范围

- 初审时四组主机与 AArch64 QEMU 功能测试共执行 101 条命令，补充测试 12/12 通过，覆盖显示提交、蓝牙、无线、诊断及引导。最长启动参数 1006/1023 字节，日志压力样本 7040/7168 字节。复审重跑受影响的前端、打包、遥测、蓝牙主机模拟和诊断测试。测试 Data 种子两次回读，未生成或部署目标系统镜像。
- 128 个 Ath12k 对象。双 IOUC 仿真中 39 次同进程 GET19 重播 1 次，主动注入 8 次扫描后 144 次 GET11 返回 136 条记录及 8 次列表结束。未模拟真实 airportd 的决策。
- 240 组私有纹理布局，复审时验证默认、应用及 WindowServer 共 15 个独立 AIR 缓存键，arm64e ARC 片段编译通过。四个完整 Mesa 编译单元均引用选择函数，编译失败模拟与正常退出后源文件逐字节恢复。上游与本地 test_submit 夹具均遗留 644 笔、2,621,832 字节分配。
- 固定源码 161 步 XNU 补丁重放，macOS 26 arm64 Mach-O 严格交叉链接使用本地测试桩，含缺符号反例。未用完整 Apple SDK 链接整套内核或插件。

**Hardware: NOT RUN**。没有暂存、提交、推送、触发 CI、写入外接盘或重启。
