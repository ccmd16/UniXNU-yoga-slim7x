# Yoga 83ED after run 153

## What happened on the device

Revision `ba80ce4668825e2d4e143cf2af6e5fcceab9bdfa`, [run 153](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51079523620).
Read the existing external journal using `read_log` in
`tools/read-yoga-boot-log.py` and `latest` and `summarize` in
`tools/yoga-native-io-summary.py`. CRC-valid sequence 4229, panic 0,
65 heartbeats. The owner reported normal typing apart from Caps Lock,
visible bands and dark edges, stuttering and no listed networks.

* 89.961 Hz, 20827 display IRQs, 3161 CB4 flips, 38 repeats, zero
  XR10 copies, 55 active intervals on CB4. The busiest measured interval
  produced 58.24 fresh latches/s. This is workload dependent. The snapshot
  has no shutdown timeout or explicit final power-off acknowledgement.
* 8089 accepted user submissions (3229 WindowServer), no refusals.
  Hardware and software fence prefixes both reached 8098. No CP error,
  hang or recovery. Peak acknowledged vote 1250 MHz, 1386 transitions
  with zero failures. Votes do not directly measure the PLL.
* The WindowServer mask was 1211203903. Apple4, imageblock slicing, new
  compilation and store, both pass routes, fragment inline transparent
  border and premultiplied over were observed. These are process-wide
  observations. They cannot identify which shader painted a given control.
* Station flags progressed from 7 at 23.376 s to 2 at 33.396 s to 10
  at 63.449 s. Radio firmware mask 31, 98 interrupts, one power attempt.
  INFO succeeded with RF off. No scan was sent. The UI reported 208
  ioctls, 23 client requests and zero scan sets, GET 11 reads, records
  or events. The previous ready gate could suppress DRIVER_AVAILABLE
  indefinitely in that order. The caller and intent of OFF are unknown.
* Bluetooth reached stage 9, 1112 patch and 40 NVM segments, host flag 1,
  zero TTY opens and zero HCI commands. Discovery was not exercised.

## Design and comparison

Use [NativeMetal 7b8620cb](https://github.com/UniXNU/NativeMetal/tree/7b8620cbd28a257d87d67d1ce3298dd4ad7f8911)
and the board-specific parts of [sqlsec c0d3d987](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools)
as the reference for this comparison. No old NativeMetal branch is built.
Keep the portable gen2 chip patch separate from WindowServer policy.

| Reference mechanism | This device |
| --- | --- |
| PM4 mode 9 | On a WindowServer X1-85 device, prefer direct single-sample rendering even with scissor or eligible FB fetch. Keep backed attachment, pitch, layer, MSAA, explicit GMEM and raster-order checks. Ordinary direct rendering already uses NO_FLUSH. Preserve real ordered feedback dependencies. |
| Track A 1, 3, 5 | Upstream IbWriter tracks dirty domains, defers SYSMEM end flushes, chains single-MRT register programming and scopes same-domain barriers. Reuse this machinery including heap alias checks. No unconditional segment-tail blit flush or blanket barrier removal. |
| Track A 2 | Warm five formats with two clear pipelines per format asynchronously, restricted to a stored single 1x target. Keep the original load action before publication, on compile failure, with visibility or depth, or on unsupported layouts. Restore bindings and keep the dirty rectangle after the internal draw. |
| Track A 4, 6 | Upstream already has a 48 MiB single-texture limit, 192 MiB/128-entry WS pool, and 64x32 scissor overlap tracking. |
| Shader, sampler and surfaces | Retain the transparent border, LOD, TXF, alpha and b3a8 view rules. The v325 shared sqrt/rsq fold can produce infinity times zero. Use native IR3 square root for X1-85 fragments, widen non-exact half self-dot norms and restore the half result. The yib6 revision covers disk and seed reuse. |
| Retirement and notification | Share a successful per-command-buffer fence observation between scheduled notification and completion. Serialize shadow writeback per queue, keep reservations until retirement and drain on overlap or unknown identity. Preserve submit-only waits, fault propagation and custom callbacks. |
| Kernel ABI | Negotiate compact method 21 with a 4080-byte limit, 32 IB and 160 access maxima, 168 combined entries. Keep method 19. Method 22 in the reference binds a UBWC scanout surface. It is incompatible with this linear dual-plane consumer and is left closed. |
| Wi-Fi | Announce en0 availability independently of RF power at registration, first capabilities query and control INFO. Keep explicit OFF, reject truncated power inputs, preserve pending ON. Cache-only requests reset the cursor without scheduling phantom completions. Acknowledgement of cancellation never refreshes an expired BSS. Keep the 35-second refresh and 60-second expiry. |

## Reproduction and acceptance

From the device directory, with pristine checkouts NM, CORE, KITS and
the pinned radio source trees SQL and ATH, run

```sh
python3 -B tests/yoga-compositor-clear.py "$NM"
python3 -B tests/yoga-pm4-sysmem.py "$NM"
python3 -B tests/yoga-render-fix.py "$NM"
python3 -B tests/yoga-submit-flow.py "$NM" "$CORE" "$KITS"
python3 -B tests/yoga-wifi-board.py --sql "$SQL" --ath "$ATH"
python3 -B tests/yoga-worker.py
```

The host half/FTZ model produced 1228 mismatches before and zero after
across 3509 mask samples. PM4 checks cover 72 upstream, 72 compositor
and 72 explicit GMEM preference comparisons. The test_submit leak
fixture retains the same 2621832 bytes in 644 allocations in both builds.
The offline Mach-O link uses synthetic imports. Hardware: NOT RUN.

Read `gpu_flow` as method 21 success/error counts followed by five
WindowServer observations (async retirement, shared notification, direct
pass, internal clear, widened geometry). A set bit means the process hit that path at least once. Read `wlan_path` as SET 19 OFF, ON, capability
queries, and latest scan errno plus one (zero means unseen). Compare UI
edges, active drag intervals, GPU errors, the first and second network
lists and authenticated traffic. Retest the existing power and input
features. The fallback is run 153.
