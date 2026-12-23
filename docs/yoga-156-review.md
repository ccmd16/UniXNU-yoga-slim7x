# Run 156 review and proposed 157 experiment

[Run 156](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51258590752)
built `46d43ab9fb869de44a893c91d0ba56793e987b12` for 26C5035r.
The owner confirms Settings, Applications, Calendar and Dock now display
their icons. Keep this release as the next menu fallback. The previous
experiment changed two things together and does not isolate which restored
the icons. Hardware for the proposed changes: NOT RUN.

## Evidence recorded before changes

The latest verified journal is sequence 4466, panic flag 0, 84 samples.
The preceding menu had run 156 as default. Use the matching snapshot with
`python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin`.

```text
gpu_ws=13205/0/50341951/7990/5/5/7985/75254/44684/0/0/0/0
gpu_flow=0/0/1/1/0/0/0
wlan_link=0/2/0/0/49/16783361/16783361/769
wlan_access=11/10/0/0
wlan_ctl=7/2/5/65793/25
wlan_ui=1/281/0/0/0/0/83886337/0
bt_host=33652737/0/0/0/0/0/0/0
```

* At 380.468 s DP3 still read 90006 mHz. At 388.488 s DP3 cleared,
  the Bluetooth worker reported 5 and the CB4 release field changed.
  The earlier Bluetooth samples were 9/0/517/1112/40/0. The final 5
  cannot supply the missing launchctl exit code. CB4 latched 7856
  frames, with six repeats and zero XR10 copies.
* 7990 direct candidates yielded five async retirements and five writer
  completions. 7985 timed blocks totalled 7.5254 seconds with a peak
  of 44684 us. These counters combine sites. The capture marker is a
  sticky bit, so treating all 7985 blocks as proven capFence waits would
  overstate what the log measured. No drawable or present marker fired.
* The signed one-shot reached H4 and reported release_failed before the
  resident listener. No XPC or TTY activity followed. The existing
  service-target bootout returns early. The [reference installer](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/docs/zh-CN/install.md#L388)
  disables the original job, uses a plist path for bootout, then attempts
  the replacement independently. Its image is 26C60. Our build is 26C5035r.
* Five scan completions, 25 BSS in the last report, eleven opens, ten
  admin opens, two client SET 19 requests and 281 handled client requests
  still produced zero scan requests and zero GET 11. There is no caller
  identity or per-type failure trace in this data.
* No fragment round marker fired. Only the edge/edge sampler marker
  fired on observed BGR10A2 draws. Both GMEM and SYSMEM were encoded.
  This does not identify the path of one particular control.

## NativeMetal comparison

The [pinned frontend](https://github.com/UniXNU/NativeMetal/blob/7b8620cbd28a257d87d67d1ce3298dd4ad7f8911/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm#L13450)
excludes external updates, shadows, UBWC, two mobile formats and in-use
surfaces from synchronous capture. This build omits the CA hook. An idle
direct b3a8 destination can therefore reach the capture fence. Requiring a
previous Metal drawable presentation misses the IOMFB path.

Compare [the underlying frontend](https://github.com/UniXNU/NativeMetal/blob/f884d7ea60213e366d6b3da4d3427ac151b41ad2/cpp/air-to-nir/src/air_to_nir_cabi.cpp#L207)
plus [the X1E patch set](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools/stage4-native-metal)
with the staged 7b8620cb sources. The reference passes the bare 32-bit
ID. Mesa 85fda3b sets fuse bits 47..32 on wildcard comparison. Both lookups
are expected to select the same Adreno X1-85 record. The reference
partitions constants 128/384, disables predication and retains native Gen7
delay slots for this chip. The new frontend also has a conservative
secondary compiler. These are distinct from the PM4 routing experiment.

### Device table and compiler state

`tests/yoga-ir3-device.py` generates the register and device headers from
the pinned Mesa tree. It uses the actual `fd_dev_info_raw` and
`ir3_compiler_create` on ARM64 Linux. The test omits debug initialization
and the unused disk cache. It never executes a shader. The two input
pointers refer to distinct IDs. It normalizes just that pointer for a
byte comparison of the zero-allocated IR3 instances with identical options.

| Observation | Reference | Local 7b8620cb |
| --- | --- | --- |
| Mesa lookup input | 0x43050c01 | 0xffff43050c01 |
| Raw table result | Same 788-byte object | Same address and fields |
| IR3 initializer before frontend policy | Same 496 bytes except input pointer | Same, including NIR options |
| Default ALU / non-ALU / CAT3 src2 | 2 / 5 / 1 | 2 / 5 / 1 |
| Conservative scheduling | 6 / 0 override on A750 only | Additional 6 / 0 compiler for selected retries |
| Graphics constant limits | 128 / 384 after the raw 512 / 512 defaults | Same split, also applied to graphics retry |
| Hardware predication | Disabled | Disabled by default |
| Early preamble | X1-85 inherits Mesa true | X1-85 uses the A740 wave-0 default, false |
| Alias RT and preamble constants | False | Both false on X1-85 by default |
| Scalar ALU | Enabled | Also has a no-SALU variant for single-thread compute |

The raw initialization comparison does not include later frontend overrides.
There is no evidence here for changing the chip ID, scheduling delay, constant
partition or early preamble. The latter is a real policy difference to revisit
only with relevant draw evidence.

### Correctness changes examined

| Source | Comparison and decision |
| --- | --- |
| air_to_nir.cpp | The five compat hunks already have their substantive added lines in the upstream pin. These cover Tier-2 64-bit bounds and null slot handling, single-view values, compare/exchange and unbound graphics buffers. v59 also changes structured control flow, thread indices, barrier flags, matrix and bfloat lowering. Those changes are not an isolated UI fix. Remove only the board round rewrite and its reflection bit. yib9 prevents reuse of yib8 shaders. |
| ir3_pipeline.cpp | Keep upstream pre-gen8 FTZ division handling, subnormal chains, bindless and read-only tracking. The donor uses different loop and preamble optimizations. No new arithmetic rewrite. |
| descriptors_a740.cpp | The upstream buffer element clamp uses a named 27-bit limit. The same valid zero-sized null texture descriptor and zero swizzles are present. No blanket edge-to-border remap. |
| emitter.cpp and ib_writer.cpp | Check segment changes before and after budget splits, restore graphics bindless state and track tokens across IB continuations. Upstream uses a per-slot dirty mask. The donor also changes alias-range barriers, readback publication and pass endings. Retain the working upstream synchronization and compare only routes. |
| sysmem_3d.cpp and gmem_a740.cpp | Gen2 ordered feedback uses FLUSH_PER_OVERLAP on both routes. v59 mode 9 also changes MRT writes, end flushes and primitive ordering. Keep them separate from the test. Preserve native clear, scissor handling, array size, resolve limits and split barriers. |
| WS and pool policy | Both already choose a 96 MiB total pool on large UMA. The local pop path excluded BOs above 4 MiB even though the allocator and recycler accept 16 MiB. Apply their size helper to WS reuse. Keep ordinary application behavior. The donor throttles two optional probes absent from our build. Upstream already samples the arena clock every 16 slices. |

The reference [90.02 FPS drag](https://github.com/sqlsec/Snapdragon-Hackintosh/blob/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/docs/zh-CN/benchmarks.md#L70)
does not compare pixels or isolate routing. Mode 9 prefers SYSMEM for
eligible 1x passes. Nothing in this record establishes that GMEM causes
horizontal streaks.

## Proposed changes to review

**Display.** A direct writable color or resolve attachment from X1-85
WindowServer can skip the one-shot capture wait when it is a linear
2944×1840 two-plane b3a8 surface. This includes later store action changes.
No prior drawable presentation or nonzero pitch is required. Keep capture
ordering for replayd, read-only aliases, ordinary blits, compute and other
processes. A capture using the very same full-screen render target shape
and role cannot be distinguished here. Validate screenshots explicitly.
Keep application shadow writeback and CB4 fences unchanged. Inspect
gpu_ws bit 14 for an exemption and bits 30 and 31 for residual b3a8 and
other capture classifications. A single wait averaged about 942 us in
run 156. The measured waits alone do not explain the full frame time.

**Bluetooth.** The run 156 staged archive contains the two matching plists,
the 0755 helper at `/private/var/ngpu/Wireless/BlueTool`, and its CI-verified
CDHash in the owner TrustCache module. Those are previous-build facts.
Run 157 needs its own signature and device evidence. The signed starter
checks the existing root-owned helper paths, H4 and TTY state. It disables
the original service and tries bootout by stock plist path. A failed
bootout still leads to enable and bootstrap of the custom job. Wait for
the listener before restarting bluetoothd. If registration fails, attempt
to release our job and re-enable and bootstrap the original one.
Disable records a persistent launchd override in the active Data environment.
The original system plist and executable remain unchanged. The fallback
menu alone does not undo a persistent Data override.

The first eight bt_host words keep the original meaning. The appended
eight report disable stock, bootout stock, enable board, bootstrap board,
restart bluetoothd, bootout board, enable stock and bootstrap stock. Zero
means no report. High 16 bits encode exit, errno and signal as 1, 2 and 3.
The low 16 bits contain the actual value. A root-only four-byte sysctl
records the outcome without performing a command. Check input size and
index before writing its fixed array. The listener marker only confirms
resume. Require an external XPC peer, boot or init, TTY and HCI progress
to establish real consumption.

**Wi-Fi.** Use the reference 13-name list on en0 and synchronous service
registration. Keep admin checks for SET. For the infrastructure adapter
selectors 0 and 6 carry requests, 1 returns one, 5 and 7 return zero.
Selectors 2 to 4 are AWDL-only in the donor. No missing infrastructure
GET or SET switch case was found. GET 12 still returns 23 bytes, starting
with `4e f6 4a 00 00 40 03 00 00 18`, followed by zeroes. Preserve
the IOBuiltin, IO80211Controller and Infrastructure properties. The
reference held-BSS reader accepts short prefixes and does not require
a live control owner. Remove both extra preconditions from GET 11.
Keep explicit OFF, copy bounds and the individual 60-second age check.
This changes delivery after a request. It cannot by itself explain zero
requests on the previous boot.

wlan_errors holds the three most recent and three most frequent distinct
failures among 64 tracked keys. Each reports SET in bit 31, numeric type in
bits 30..16, errno in bits 15..8 and count in the low byte, capped at 255.
The last two words hold disconnect count and transport event with station
flags and preceding failure. A socket close carries no user process exit
status. No SSID, address, credential or packet body is collected.

## Review and retest

Do not deploy from this review. After approval, use run 156 as the fallback.
Test the baseline first with no file, then scroll, drag, take a screenshot
and inspect the same Search and Quit edges. Repeat with the two commands
below on the test macOS desktop, one at a time. Use the same window size,
position and wallpaper. Wait for the first comparison to expire before
starting the second. No reboot is needed between modes.

```sh
echo sysmem | sudo tee /Library/Preferences/org.unixnu.yoga.ws-route >/dev/null
echo gmem | sudo tee /Library/Preferences/org.unixnu.yoga.ws-route >/dev/null
```

The driver only reads a regular root-owned file, excludes links and
group/other writes, and returns to automatic policy 30 seconds after
the file timestamp. An absent or invalid file also selects automatic
policy. The WS maintenance queue polls once per second. No file I/O
runs on a draw. The protected GPUBundles view is unsuitable for this
control. Check gpu_ws bit 7 for access failure, bits 26/27 for accepted
requests and 28/29 for actual PM4 routes. Bits are cumulative. Only
eligible 1x passes can change. Planner exclusions, ordered feedback,
MSAA and required barriers stay in force. No emitted marker means that
comparison is inconclusive. Verify Wi-Fi lists and actual traffic twice,
then Bluetooth discovery and pairing, input, brightness, battery and shutdown.

## Local evidence for the review

The tests ran with the same AArch64 WSL and pinned inputs used for run 156.
No source was published or written to the USB by these tests.

```sh
python3 -B tests/yoga-driver-review.py "$core" "$snap" "$display" "$gop" "$nm" --kits "$kits" --owned-armcpu "$owned" --arm-vm-init "$vm" --mesa "$mesa"
python3 -B tests/yoga-wifi-ethernet.py --sql "$sql" --fixture "$abi"
python3 -B tests/yoga-wifi-board.py --sql "$sql" --ath "$ath"
python3 -B tests/yoga-wireless-helpers.py --stage "$sql" "$ath"
sh package/yoga-wireless/test-bluetooth.sh
```

* 100 driver commands across four suites passed. The 12 supplementary
  checks include two bare EL1 QEMU tests. Both Mach-O macOS 26 worker
  variants linked with synthetic system imports. Each failed with exactly
  eight missing symbols in the negative control. No full Apple SDK link.
* 161 ordered XNU patch checks passed. The wide log fixture occupies 6624
  of 6656 bytes. Old and new snapshots and overflow handling passed.
* The full NativeMetal Rust workspace passed 133 tests. Upstream and
  adapted test_submit retain the same 2621832 bytes in 644 allocations.
  ASan and UBSan coverage is separate from that known leak.
* The staged PM4 test emitted the clipped framebuffer-fetch pass using
  SYSMEM and the native-size target using GMEM. It restored default
  packets at expiry and retained MSAA, ordered feedback and barrier rules.
  These are command stream tests with no panel pixel comparison.
* The wireless tests covered the two request formats, all infrastructure
  selectors, short and stale GET 11 reads, control closure, bootout exits
  1, 5 and 113, late listener failure, rollback and exact result decoding.
  Launchd acceptance, signing of the changed helper, real UI behavior and
  capture correctness require a subsequent approved build and device test.
