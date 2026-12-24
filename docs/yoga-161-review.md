# Yoga 83ED · #162 本地复审

**结论**　修正了主接口属性被覆盖和 GET12/19 同步发通知的风险。现有快照没有主线程栈，也没有蓝牙 IPC 原文，尚不能把某次 ioctl 定为阻塞点，或认定 bluetoothd 因为权限失败而拒连。#162 未上机。

## 5037 时间线

基线为 [#161](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51514043771) 的 `30d22317dbf32214f923440cdd8494c687544c38`。只读解码 124 个样本，panic=0。下表时间来自内核心跳，用户给出的健康检查时间来自系统日志，两者未校准到同一时间原点。

| 内核时间 | 观察 |
|---|---|
| 13.37 s | H4 stage=9，固件 1112+40，错误 0 |
| 33.41 s | airportd 已读 9 次 GET19，新进程计数已为 1 |
| 43.42 → 53.43 s | 同一进程的 GET19 从 15 升至 26 |
| 63.45 s | GET19 累计 33。BlueTool 已监听，bluetoothd 重启命令成功 |
| 628.78 s | 首次见 GET194、175、108 各一次 102，同样本首次见 GET353 成功 |
| 636.80 s | 首次见 diag_bits=9964529，GET19 累计 72 |
| 684.92 s | GET19 累计 76。仍无 SET10/86 或 GET11 |
| 708.98 s | 最后一次采样，18 轮底层扫描、8 条 BSS。蓝牙错误 5 只在此时出现，与停机时 pump 结束路径相符 |

## Wi-Fi

机主记录的 `gRunLoop Health check NOT alive` 给出最后签到 46.321695 秒、失联约 603.84 秒。它能证明监测对象失去响应。GET19 在前后持续增长，一次性通知可能早已完成，其他线程仍能访问驱动。缺少栈时，无法区分主线程卡在内核调用、用户态同步等待还是未处理健康检查源。

- [IONetworkingFamily-188 的 setUnitNumber](https://github.com/apple-oss-distributions/IONetworkingFamily/blob/IONetworkingFamily-188/IONetworkInterface.cpp#L1684-L1696) 会重写 IOPrimaryInterface。[默认实现](https://github.com/apple-oss-distributions/IONetworkingFamily/blob/IONetworkingFamily-188/IONetworkInterface.cpp#L391-L405) 查询控制器的上级，Yoga 此处是共享 IOResources。现在 X1EWifiInterface 在原虚槽按 unit 0 应答，不修改共享父级。诊断区分属性缺失、No、Yes。[configd 优先检查 IOBuiltin](https://github.com/apple-oss-distributions/configd/blob/585b7f2fca293f4642d21d15c5daf187f63c4796/SystemConfiguration.fproj/SCNetworkInterface.c#L1899-L1906)，primary=0 本身不能证明是唯一阻断条件。
- 对照 [26C5035r 接口匹配和扫描记录](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/docs/drivers/wifi-menu.md#L460-L474) 与 [Piano 的 GET19 重播](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/package/PianoWifi/PianoWifi80211.h#L745-L758)。GET12/19 用固定长度回复，跳过通用扫描结果分配和状态锁。请求端只标记通知需求，工作线程在释放控制锁后合并发送 55 和有效缓存通知 15，保留主动扫描完成事件 10。未伪造扫描请求。
- [公开编号](https://github.com/OpenIntelWireless/itlwm/blob/53c51c2cdd6e4b69beb91f310d74c53422b0f8bd/include/Airport/apple80211_ioctl.h#L196-L282) 对应 108 TX_CHAIN_POWER、175 DESENSE、194 DESENSE_LEVEL。[同版 wm1](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/docs/drivers/wifi-menu.md#L251-L275) 记录缓冲长度为 88、16、8，三项返回 102 时仍有 57 次扫描。未找到 27.3 完整字段约定或本机真实逐链功率和降敏数据。保留 EOPNOTSUPP，解码器显示名称。不得以频道功率或全零回复冒充实测。
- 新增 `wifi.notify`。requested 与 batches 分别是请求和合并后的批次。在途数低 16 位，最老可见请求在高 16 位，区分 GET/SET。最多追踪 16 条明细，超过部分只计数。max_handler_us 只统计已返回的处理函数，不含用户态或 IOUC 描述符搬运。

## 蓝牙

复核 #161 本地回读包，3 个可执行文件的 4135 个代码页和 4 个 TrustCache 模块通过。启动器未声明第二个端口，板端是唯一声明 `com.apple.BlueTool` 的 addon 任务。原厂查询返回 113，板端加载与主机重启均返回 0。此次没有运行原厂 bootout，不能把它记作返回 0。监听无错误，XPC peer、TTY 打开、HCI 命令均为零。原来的 bt_ipc_issue 汇总 bluetoothd、BlueTool 和 YogaBlueTool，无法反推是哪一个进程或哪条错误。

对照 [sqlsec 的监听及延迟重启](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d987/tools/stage5-bt/x1e-bluetool.c#L85-L185)、[QcaBluetooth 的运行时构建](https://github.com/UniXNU/QcaBluetooth/blob/a47409377c4f150fa8a92e5c6199a1c9bb376e2b/tools/build-userland.py#L41-L81) 与 [同构建的 HCI 依赖](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/docs/drivers/bluetooth.md#L256-L266)。后两者使用额外用户态适配，不能直接推断本机行为。固定系统配置已选 IOBluetoothFamily，选入内核也不证明控制器已发布。没有修改苹果二进制、权限、签名、SIP、启动顺序或消息成功条件。

1. `bluetooth.host.registry` 核对 chosen、DT、IOService 的地址、编码和速度读回，只记录匹配位。
2. `pre` 和 `post` 检查已有重启动作前、成功约 3 秒后的控制器与 HCIUserClient。未检查或查询失败时对应字段为 null。发现子节点也不能证明是哪个进程打开。
3. `messages` 在真实消息回复后，异步按 [SecCode 的 XPC 接口](https://github.com/apple-oss-distributions/Security/blob/main/OSX/libsecurity_codesigning/lib/SecCode.h#L193-L211) 区分 bluetoothd 路径、其他或未知。只作诊断，未创建测试 peer。高位表示本次启动曾看到的状态，低十位保留原有 HCI 进度。
4. 若两侧均查不到控制器，先查 Family 实例与发布。若控制器存在但无 client，先查主机启动和匹配。若 client 已有却仍无 peer，结合原文查服务查找与连接。出现真实请求后再判断脚本回复与 TTY。

## 实机操作

- 开 Wi-Fi、蓝牙并复现。**先执行 `sudo /var/diag`，再测试窗口重建**。按 [log 手册](https://manp.gs/mac/1/log) 使用 `--last boot`，只取系统仍保留的本次启动日志。五个进程各自保留错误头尾、IPC 和近期上下文。RAM 兜底打印每个进程首 2 与末 4 条错误、关键 IPC 和失活行。命中失活时尝试 `sample airportd 1` 并摘取主线程帧，采样被拒会显示返回码。脚本还显示 HCI 节点、主接口状态与 AirPort 配置数量。密码字段脱敏，网络名、地址仍可能出现在系统日志原文中，照片外发前检查。
- `sudo /var/ab wbcm` 等启动档有效 300 秒。约一秒后原 WindowServer 会报告 `adreno.ws_pending`，`ws_last_armed` 保留末次请求。脚本只在实际服务与 PID 核对后打印手动重建命令，不会自行执行。先保存工作。[launchctl 的 kickstart -kp](https://man.freebsd.org/cgi/man.cgi?apropos=0&manpath=macOS+13.6.5&query=launchctl&sektion=1) 会终止原实例并请求新实例，可能强制退出桌面或黑屏，未验证本机能在数秒内恢复。没有依赖 HUP 语义。
- 重登后确认进程 PID 更换、pending 清除，并核对 `ws_b_selected / ws_e_selected / ws_f_selected / ws_mesa_selected` 和实际编译路径。过期或 `sudo /var/ab a` 会撤销待启动请求，已创建的 Metal 设备保持原档，下一进程才恢复默认。重启清空 RAM。实时 s/g/u/t/ut 保持 30 秒，默认渲染和提交策略不变。

## 验证范围

四组离线功能测试 101 条命令，补充 12/12。161 步 XNU 补丁重放、Wi-Fi 与日志写入器 macOS 26 严格交叉链接含缺符号反例、双 IOUC 17 条模拟 BSS、128 个 Ath12k 对象、蓝牙 H4 及 ASan/UBSan、240 组布局、15 组独立 AIR 缓存键及 299/300 秒边界。日志压力 7098/7168 字节，最大启动参数 1006/1023。上游与本地 test_submit 夹具均有 644 笔共 2,621,832 字节未释放。

交叉链接采用模拟 SDK 和系统导入。未运行原生 Apple SDK 全量构建、真实 launchd 或硬件验证。Hardware: NOT RUN。本轮没有暂存、提交、推送、触发 CI 或写外接盘。
