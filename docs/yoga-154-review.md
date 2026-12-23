# Run 154 and the X1-85 display path

## Evidence and constraints

[Run 154](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51097827653)
built device revision `c54f684525acd395f8d61bd0bff926a616591040`. The owner
reported missing icons and Dock, horizontal streaks at rounded controls,
uneven edges and slow interactive animation. The latest CRC-valid snapshot
was sequence 4304, panic 0. Read it with
`python3 -B tools/yoga-native-io-summary.py --snapshot kernel-boot-log.bin`.

* The panel measured 90.033 Hz. 27316 display interrupts, 6855 direct CB4
  latches, six repeats and zero GOP copies. Between 145.607 and 227.979 s
  there were 3486 new latches in 82.372 s (42.32/s), 3512 WindowServer
  submissions and 7414 display interrupts. The fastest measured interval
  reached 74.74 new latches/s. The trace has no boundaries for individual
  gestures.
* All 8455 accepted user submissions used method 21. Both fence prefixes
  reached 8464. There were no CP errors, recovery attempts or recorded
  translation faults. Direct SYSMEM, internal draw clears and fragment
  norm promotion were observed. No GMEM, asynchronous shadow retirement
  or same-command shared-event notification was observed in WindowServer.
  Submission receipts do not validate pixels or establish Dock liveness.
* Radio flags changed from 7 to 2 to 10. One accepted SET 19 OFF, no ON,
  38 capability queries, zero scan requests and no GET 11. The final
  DRIVER_AVAILABLE post returned success. The power payload was not logged.
  Bluetooth reached H4 with 1112 patch and 40 NVM segments. Host flags 1
  indicated registered queries with no recorded state read or TTY open.

## Changes for the next run

Keep [NativeMetal 7b8620cb](https://github.com/UniXNU/NativeMetal/commit/7b8620cbd28a257d87d67d1ce3298dd4ad7f8911)
and compare against [the X1E reference](https://github.com/sqlsec/Snapdragon-Hackintosh/tree/c0d3d9870e02ab16f64d8cd9a497426002b2ec89/tools).
Use run 153 as the visible fallback.

1. Remove the X1-85 forced SYSMEM decision and the clear-to-draw conversion.
   Restore upstream GMEM selection and load actions. Use the fixed manifest
   selector (19) and the original VM and job bounds. The compact wire test
   validates size and ownership, but its large case repeats one mapping.
   It cannot verify coherency for many distinct aliasing views. Keep that
   fixture isolated from the shipping driver. Linear b3a8 stays independent
   of the mobile UBWC binding.
2. Previously the asynchronous route required a shadow writeback, and the
   notification path required a scheduled handler and shared-event signal
   in one buffer. A direct linear writer can have neither. Queue eligible
   direct tails on a serial retirement queue, keep overlap checks for CPU
   writebacks and publish writer completion after the issued fence retires.
   Keep public waits and explicit producer dependencies. On the private
   direct commit path wait only for submission where safe.
3. The yib7 variant widens non-exact half self-products feeding a length
   or inverse length, including expanded squares and fused multiply-add.
   The 154 pass covered vector dots. The original X1-85 Vulkan arithmetic
   probe also failed 1228 of 3509 pixels with separate half products. Keep
   the result precision and all other uses of the products. Normalize
   MIN_LOD to zero when MIP_NONE forces MAX_LOD to zero. Observe the
   horizontal and vertical sampler modes of encoded geometry draws.
4. Decode short GET 19 outputs by caller capacity. Reject empty radio sets,
   preserve explicit OFF, queue ON promptly and re-announce power to a new
   station owner. A missing scan reply may expire only after the radio is
   idle. The repackaged signed Bluetooth helper has a separate one-shot job
   which waits for H4 and requests startup of the existing services. It
   does not replace their launchd registration or stop running processes.

## Validation

Run against unmodified checkouts of NativeMetal, the pinned framework and
the GPU test kits. Use the device checkout as the current directory.

```sh
python3 -B tests/yoga-gpu-observers.py "$core"
python3 -B tests/yoga-submit-flow.py "$n" "$core" "$kits"
python3 -B tests/yoga-pm4-sysmem.py "$n"
python3 -B tests/yoga-render-fix.py "$n"
python3 -B tests/yoga-metal-heap.py "$n" --frontend-only
python3 -B tests/yoga-wifi-board.py --sql "$gg" --ath "$ath"
sh package/yoga-wireless/test-bluetooth.sh
python3 -B tests/yoga-worker.py
```

The host fixture uses a 6656-byte format 4 buffer. The previous size
limits still apply to formats 1–3. The local Mach-O tests use synthetic
SDK imports. The upstream and patched test_submit fixtures both retain
2621832 bytes in 644 allocations. Hardware: NOT RUN.

* `gpu_flow` keeps its seven slots. 21 and both retired render experiments
  should stay at zero. 33 and 34 now identify direct asynchronous retirement
  and completed writer notification respectively.
* `gpu_ws` starts with method 19 accepted and rejected counts and a bit mask.
  Bits 0–5 indicate which of the following six WindowServer counters were
  received. They cover candidates, asynchronous work, successful signals,
  blocked commits, accumulated wait in 100 us units and peak wait in us.
  Each saturates on the wire at 2097151. Reporting follows the first and
  every 64th successful WS submission. The last four fields cover Dock
  Metal initialization, successful and rejected submits and last error.
  This is process activity, not a crash report. Bits 6–12 of the mask
  track expanded geometry, actual geometry draws and sampler axis pairs.
* `wlan_link` measures power requests at the outer boundary, rejection
  counts, GET and SET widths and errors, and power notification status.
  Check ON, scan, GET 11, join and network traffic in that order.
  `bt_host` distinguishes startup, service requests, XPC, TTY and HCI.
  A successful launch request alone cannot validate scanning or pairing.
