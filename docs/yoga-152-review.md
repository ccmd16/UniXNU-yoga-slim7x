# Yoga 83ED after run 152

## Hardware baseline

Device revision `ed2ab511c6c3373b360e8df206bb217ff56f3309`, latest valid
snapshot 4163, panic 0. Read with `tools/read-yoga-boot-log.py` and
`tools/yoga-native-io-summary.py` on the existing external journal.
The owner still saw long horizontal bands next to rounded controls, dark
edges, late typing and no visible networks or working Bluetooth.

* The panel ran at 89.996 Hz with 51125 IRQs, 5610 CB4 latches, 249
  repeats and no XR10 copies. Keep the display consumer unchanged.
* 23/48 HID-to-WindowServer submit intervals exceeded 33 ms. The maximum
  was 167034 us. This interval also includes userspace processing and
  unrelated submissions. It cannot establish key-to-photon latency.
* `wlan_ctl=47/1/1/65793/20` showed a completed scan and 20 BSS records.
  A successful first scan could suppress further scans beyond the
  60-second result lifetime. Refresh at 35 seconds and handle cached and
  live completion, cursor reset and GET 11 separately.
* `bt=9/0/517/1112/40/0` showed loaded firmware and no TTY open. Publish
  the TTY early, gate use on H4 readiness, coordinate the BlueTool request
  with the loader and observe host commands and HCI responses separately.

## NativeMetal source audit

The build pins [7b8620cb](https://github.com/UniXNU/NativeMetal/commit/7b8620cbd28a257d87d67d1ce3298dd4ad7f8911)
including [#95](https://github.com/UniXNU/NativeMetal/pull/95) and
[#96](https://github.com/UniXNU/NativeMetal/pull/96). Line numbers below
refer to the unmodified pin. Apply `patches/nativemetal/x1-85.patch`
independently for chip support. The second change,
`patches/nativemetal/import-views.patch`, has no chip dependency.
Both can be checked from a clean NativeMetal checkout using
`git apply --check /path/to/patches/nativemetal/*.patch`.

| Upstream location | X1-85 decision |
| --- | --- |
| Device schema, Rust caps and generated headers | Use the actual public ID 0x43050c01. Preserve distinct cache keys and reflection. |
| cpp/air-to-nir/src/air_to_nir_cabi.cpp 268–315 | Use 0xffff43050c01 only for Mesa lookup. Share A740 gen2 early-preamble rules. Keep the parallel compiler and its private result copies. |
| cpp/pm4-a740/src/emitter.cpp 1327, 4092, 4293, 4372, 4386, 4390, 5606, 5861, 6026, 6037 | Share all ten A740 checks via is_a7xx_gen2, including route, GMEM/SYSMEM and fast submission decisions. Preserve the independent A750 compute lookahead at 1361. |
| cpp/pm4-a740/src/ib_writer.cpp and GMEM helpers | Retain shared RW coherence, existing gen2 VSC/LRZ sizing and gen3-specific compute barriers. No unconditional segment-end flush. |
| rust/metal-plan/src/layout.rs 18, batch_builder.rs 9833–9963 and rust/native-metal-v2-ffi/src/lib.rs 11002–11658 | Keep gen2 geometry and scheduling. Do not enable A750-only fast paths by spoofing identity. |
| objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm 39528–39898 | Return X1-85 name, product and family and 12 core equivalents. |
| Same file 1141–1249, 17894–18003, 30565, 35079, 37640, 40664, 41665, 47098 | Retain non-750 priorities and presentation. Leave A750 scheduled presentation, mobile path, UBWC heap and pipeline shortcuts scoped upstream. No A740-only sampler or alpha fix found here. |

A740 defaults in replay, test stubs and standalone tools do not select
the live device. The platform layer keeps paired b3a8 views, linear
scanout, ordered retirement, partial imageblock handling and existing
LOD and border translation. It restores upstream Apple4, derivative
and render-mode decisions. The yib5 namespace separates disk and seed
lookups from older code. Marker 32 records use of an in-flight shared
compilation result. A cold or non-overlapping workload can leave it clear.

## Reproducer and limits

On the upstream pin, the CPU cache-maintenance subset excluded coherent
and write-combined imported views during root enumeration and fused
pinning. Reading a parent before writing a child could leave a read-only
manifest (0x40000001 and tag 0). Use the imported-token filter followed
by exact root checks to merge access. The fixture expects 0xc0000001
and tag 0x800000000000002a. CPU clean counts stay 0/0/1 for coherent,
write-combined and explicit maintenance. This reproduces a missing write
notification. Whether it causes the observed borders still needs hardware.

From the device repository, point NM at the unmodified pin and run

```sh
python3 -B tests/yoga-import-views.py "$NM"
python3 -B tests/yoga-metal-heap.py "$NM" --frontend-only
python3 -B tests/yoga-pm4-sysmem.py "$NM"
python3 -B tests/yoga-native-io-summary.py
python3 -B tests/yoga-worker.py
sh package/yoga-wireless/test-bluetooth.sh
```

Host checks cover both pinning methods, 72 route comparisons, 64
concurrent compiler result copies, simulated BSS expiry and H4 startup.
The upstream and staged test_submit fixtures both retained 2621832 bytes
in 644 allocations. Leak detection remains open. The local Mach-O checks
use synthetic SDK stubs. The macOS build validates the actual link.

Post-152 hardware: NOT RUN. Compare Search, Quit/Continue, menu bands,
widget edges, typing and recovery counters. Verify a second scan after
60 seconds, association and traffic, then Bluetooth discovery, pairing
and reconnect. Check brightness, battery, panel IRQ, CB4 and power-off.
