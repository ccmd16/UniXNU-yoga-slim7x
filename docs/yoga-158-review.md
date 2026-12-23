# Yoga 83ED run 158 and the proposed 159 changes

[Run 158](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51307244642)
built `74b6607371a58d7cdf3ce1263a800aabe019edbf` for 26C5035r. The private
snapshot has sequence 4856, panic flag 0 and 134 samples. New hardware: NOT RUN.

## Wi-Fi

The station completed 16 scans and last reported 17 BSS. The Apple80211
handler saw 485 client calls and zero BSD calls. No SET 10/86 or GET 11
reached it. GET 51 succeeded three times, GET 19 reported ON and no OFF
was recorded. The trace does not identify any calling process.

| GET | Observed errno 102 | Reply in this worktree |
| --- | ---: | --- |
| 96 virtual role | 18 | Physical en0, role 0. Scalar, raw word or version/value according to available space. |
| 97 virtual parent | 1 | Empty parent for physical en0, up to 16 NUL bytes. Visible in the early samples starting at 33.390 s. |
| 115 power debug | 2 | Empty caller-sized compatibility record up to 5120 bytes. No fabricated power measurements or private offsets. |
| 28 locale | 1 | Apple locale for known regulatory mappings, UNKNOWN otherwise. No radio programming. |
| 57 MCS | 1 | Existing Ath12k TX rate sample when associated with an indexed rate, otherwise 0. |

The [public Apple80211 header](https://github.com/OpenIntelWireless/itlwm/blob/53c51c2cdd6e4b69beb91f310d74c53422b0f8bd/include/Airport/apple80211_ioctl.h)
defines the request numbers and the two 32-bit words for locale and MCS.
[UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng/blob/57c106525f340cb869d4f6f98501bc7a1fcbc054/package/WifiNet.cpp#L877)
uses the station MCS. The pinned driver now carries it in byte 59, formerly
padding, with the 68-byte status size and previous offsets unchanged.
[The reference AWDL implementation](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools/stage1-kc/native-wifi/WifiAwdlCore.h#L1919-L1935)
uses role 6 with en0 as parent only for a virtual interface.

[27.3 field notes](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/docs/drivers/wifi-menu.md#L273-L275)
show 2600 bytes for GET 115, 16 for GET 97 and a scalar for GET 57.
[This compatibility test](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/package/PianoWifi/tests/apple80211_host.cpp#L1174-L1188)
uses zeroed debug data and scalar role 0. The full debug record layout is
unverified. The [interface adoption experiment](https://github.com/lenzhang/UniXNU-xiaomipad8pro/blob/db63836ae7da5cd70731462f93905010d8fcd364/docs/drivers/wifi-menu.md#L339-L345)
also illustrates why successful replies alone cannot establish a scan.

The [donor SET default](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools/stage1-kc/native-wifi/X1EApple80211.cpp#L968-L975)
accepts unknown SETs without executing them. The old failure-only table
could never reveal these. Keep that compatibility behavior. New observations
contain no network names, addresses, credentials, caller identifiers or request bodies.

- `wlan_req` holds the last three distinct SET errors and last three ignored
  SETs independently, five GET request sizes and reply kinds, a 23-bit handler
  SET count and presence bits for 47/90/93/176/193/211/267/360/382. They include
  cache, P2P, power/offload and control hints. None is treated as a station scan.
- `wlan_iouc` reports selector usage, pre-handler misses, SET envelopes and
  the last GET 12 delivery. Check that the named-scan and completion bits
  (22/46) reached the output. Compare wire SETs with dispatched and ignored
  SETs before diagnosing a missing UI request. Keep existing GET 11 expiry.

## Bluetooth

Run 158 recorded disable 0, stock bootout 5, board bootstrap 0,
listener resume, a non-connection event, board bootout 0 and no host kickstart.
There was no XPC peer or TTY open. Exit 5 cannot identify a Mach port owner.
The deployed helper ran, but the old observation discarded the event type.

The [83ED instructions](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/docs/zh-CN/install.md#L388)
install a system LaunchDaemon. The [83ED listener](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools/stage5-bt/x1e-bluetool.c#L157-L178)
and [QcaBluetooth](https://github.com/UniXNU/QcaBluetooth/blob/2e10ce0cb3282d24ba511dc3ac11b9d108ec2073/userland/BlueTool.c#L51-L63)
do not boot out the job on non-connection events.
[Apple's listener flag](https://developer.apple.com/documentation/xpc/xpc_connection_mach_service_listener)
requires a service in the calling job's plist.

Under `/Library/LaunchDaemons`, `org.unixnu.yoga.bluetool.plist` now owns
the sole `com.apple.BlueTool` MachServices declaration. Its `.start.plist`
sibling waits for H4 and performs one delayed host recovery if still needed.
Both use the same board executable, ad hoc signed arm64e with 4 KiB pages
and the paired owner TrustCache. The seed keeps the stock label disabled.
No stock binary, system volume, private entitlement or trust policy is changed.

Check `bt_xpc` for final stock and board label probe results, listener and
peer event counts, kinds and latest reason. A job listing does not establish
Mach check-in. A terminal listener failure before a peer can use one
KeepAlive retry. A peer disconnect never tears down the service. In new
records `bt_host[13]` describes non-killing board kickstart. Older records
retain the bootout interpretation. Require an XPC peer, boot/init, TTY
open and HCI scan reports before declaring success.

## Shared rendering paths

The owner saw identical artifacts during both tests. Both request and
emission bits were observed. They do not identify individual draws. Run
158 recorded 3830 CB4 flips and 3824 asynchronous retirements out of 3834
candidates. Keep the entire renderer, cache version and presentation path.

The local audit regenerated NativeMetal f884d7ea plus sqlsec v59, compat,
AIR, PM4, frontend and IR3 preparation against Yoga 7b8620cb. Among 927
selected files, 118 differ. Across 54000 sampler and 2304 linear texture
inputs the packed words agreed. Single-level tiled textures differed by
TILE_ALL. The viewport/scissor and common blend-state writes agreed.
Compiler preambles, fragment derivatives, dynamic filters and layouts
remain candidates. No captured failing draw or offline reproduction ties
one to the horizontal lines. A patch needs the affected intermediate
texture and an icon/Dock comparison first.

## Offline checks

Run in the device tree with cached matching sources. The full macOS SDK,
actual launchd namespace, network discovery and rendered UI remain device checks.

```sh
python3 -B tests/yoga-wifi-board.py --sql "$sql" --ath "$ath"
python3 -B tests/yoga-wifi-ethernet.py --sql "$sql" --fixture "$fixture"
python3 -B tests/yoga-wireless-helpers.py --stage "$sql" "$ath"
sh package/yoga-wireless/test-bluetooth.sh
python3 -B tests/yoga-native-io-summary.py
python3 -B tests/yoga-worker.py
```
