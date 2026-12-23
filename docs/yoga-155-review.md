# Yoga 83ED after run 155

[Run 155](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51245532009)
used revision `a9571af36cb3fec5274d36d338db20bb30352aa8`. The owner saw
all 18 Dock icons. Settings, Applications and calendar content still failed
to fill. Rounded controls showed streaks and dark outlines. The system
network list was empty and Bluetooth did not work. Use the run 153 fallback.

## Device evidence

Run `python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin`
on the private journal. The latest CRC-valid snapshot advanced from 4304
to 4381 with panic 0 and 76 samples. DP3 measured 89.914 Hz. CB4 reported
5337 fresh latches and six repeats with no GOP copy. The fastest sampled
interval reached 65.22 fresh latches/s from 173.758 to 175.766 seconds.
Gesture boundaries are unknown.

```text
gpu_ws=8549/0/2239/5306/4/4/0/0/0/0/0/0/0
gpu_flow=0/0/1/1/0/0/1
gpu_hw=0/8556/0/0/0/0/0
gpu_recovery=0/0/0/0/0/0/0/0
wlan_link=1/0/0/0/119/16783361/6145/513
wlan_ctl=7/1/7/65793/18
wlan_ui=559/15/0/0/0/0/117440769/0
bt_host=2850819/0/0/0/0/0/0/0
```

* The direct retirement and writer completion totals were already four
  at 250 candidates and never increased through 5306. Zero sampled wait
  totals cover only the old timing sites. Application writeback and Dock
  visibility cannot be inferred from these counters.
* The old mask 0x8bf showed the six sample lanes, norm draws and an edge
  sampler on both axes. No split norm or mixed-axis sampler marker fired.
  The observations do not identify an individual UI control.
* Power ON succeeded over BSD, and 119 power reads ended with an ON
  response. The station posted seven scan completions, last count 18
  BSS. No UI scan, GET 11 or join reached the request handler. No power
  refusal reached the counter. An earlier denied open remains possible.
* Host flags 0x2b8003 show H4 readiness, accepted job starts and the
  listener marker. No XPC peer, TTY open or HCI traffic was recorded.

## Scope and comparison

Keep [NativeMetal 7b8620cb](https://github.com/UniXNU/NativeMetal/tree/7b8620cbd28a257d87d67d1ce3298dd4ad7f8911).
Use [the reference](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools/stage4-native-metal)
for comparison. Retain selector 19 and the linear b3a8 display contract.

1. Restrict the extra retirement lane to X1-85 WindowServer. Ordinary
   applications again use the upstream synchronous shadow body. Register
   pending ranges before leases under one process-wide lock. Serialize
   completion delivery using a per-command semaphore and a queue-local
   sender. Preserve the actual fence result, writeback and notification
   order. Surface sharing across processes still depends on native
   fences and producer completion. Never use a process-local table as
   an interprocess lock. Distinguish already-presented native drawables
   from one-shot captures. Count capture, segment, overlap and mixed waits.
2. Remove the half norm transformation. Both sources expose 0x0e half
   and 0x54 single FP config by default. Restore standard BGR10A2, which
   the frontend maps as format 94 and the PM4 packer supports. Keep
   extended XR disabled. The reference gives no basis for converting all
   edge samplers to transparent borders. Retain the separate alpha plane.
3. Compare the four 85fda3b IR3 source files. Keep existing subgroup
   reductions, IMUL optimizations, offset math and preamble layout. The
   proposed shift cancellation in ir3_nir_lower_io_offsets.c loses the
   original truncation for large inputs. For example a 32-bit 0x40000000
   shifted left by two then right by two yields zero. The subgroup and
   preamble optimizations do not identify a failed UI draw. Port only
   the atomic GCM option access in ir3_nir.c under a checked source digest.
   Restore the source after Ninja. The compiler build retains upstream
   parallel workers, guarded retry, bindless checks and half division.
4. AIR round was lowered to nearest-even alongside rint. At pixel centers
   this produces indices 0,2,2,4 for 0.5,1.5,2.5,3.5. Implement ties away
   from zero for round in X1-85 fragments. Keep rint unchanged. Use yib8
   for disk and seed lookup. Validate every half encoding and 5889 float
   ties with adjacent inputs using Mesa NIR. Whether the streaks or
   outlines involve these shader operations is still unknown.
5. Use the existing UniXNU named-client mechanism on the en0 interface,
   preserving administrator SET checks. Permit early type-0 negotiation.
   Track successful, admin, early opens and refused scans in wlan_access.
   Check UI scan requests, returned records, a second scan and real traffic.
6. Use one signed Bluetooth executable and two launch jobs. Only the
   starter is auto-loaded. After H4 with no active TTY, verify the files
   and hand off the Mach service for this boot. On failed registration
   attempt restoration. Do not install over /usr/sbin or disable a system
   service persistently. Check bits 24 to 30 for handoff progress and errors.

## Offline checks and hardware acceptance

Use clean source inputs and the Mesa generator dependencies. The host driver
suite takes the same arguments as before plus `--mesa "$mesa"`.

```sh
python3 -B tests/yoga-mesa-ir3.py "$mesa"
python3 -B tests/yoga-air-round.py "$n" "$mesa"
python3 -B tests/yoga-submit-flow.py "$n" "$core" "$kits"
python3 -B tests/yoga-metal-heap.py "$n"
python3 -B tests/yoga-wifi-board.py --sql "$sql" --ath "$ath"
python3 -B tests/yoga-wifi-ethernet.py --sql "$sql" --fixture "$abi"
python3 -B tests/yoga-wireless-helpers.py --stage "$sql" "$ath"
sh package/yoga-wireless/test-bluetooth.sh
```

Hardware: NOT RUN. Check Dock and application content separately. Compare
a sustained drag, scroll and screen capture. Read the low six sample bits,
round marker 6, route bits 13 through 24 and BGR10A2 draw marker 25.
Bits 8 through 12 now describe the latter target. Writer completion tracks
the native committed write, not receipt by another process. Validate list
updates, a real connection, Bluetooth scan and pairing, keyboard, brightness,
battery, CB4 and power-off. No hardware result follows from the host tests.
