# Run 157 field notes and proposed 158 checks

[Run 157](https://github.com/ccmd16/UniXNU-yoga-slim7x/actions/runs/51287245262)
used `7e4e7faf14e16476516cbe25ab9dc1e3568c582c`. The verified private
snapshot has sequence 4633, panic flag 0 and 166 samples. The changes under
review have only been tested offline. Hardware: NOT RUN.

## Wireless

At 33.416 s SET 19 ON had succeeded. The station completed three scans
with 19, 16 and 21 BSS. At 173.744 s it was still powered. By 177.763 s the
second client SET 19 had switched it off. GET 19 reported OFF and station
flags changed from 47 to 10. Control closed only at 1045.874 s. The client
count of 400 measures handled requests across processes. There were no
Apple80211 SET 10/86 or GET 11 requests. The snapshot identifies no sender.

GET 51 EINVAL first appeared in the sampled error table at 157.673 s with
two hits, eventually eleven. The table has no length or request sequence.
On both run 157 and sqlsec c0d3d987 the byte helper rejects a null data
pointer. The user client intentionally uses a scalar when request length
is zero and output space is at most four bytes. The generated handler now
returns the three country bytes in a cleared scalar in that case. Data
requests still report length three. The client copies only bytes written
within both lengths.

| GET | Offline comparison with c0d3d987 en0 |
| --- | --- |
| 12, 13, 14, 15 | 23-byte caps, state, supported/active PHY and station mode exercised |
| 19 | Existing Yoga scalar, 4/8-byte and radio record handling retained |
| 27, 254 | Regulatory and hardware channel lists exercised |
| 28, 207 | No GET response defined in either implementation |
| 96, 115, 57 | Unsupported on both en0 paths. Seen with error 102 before GET 51 appeared |

The new `wlan_cc` contains two 32-bit words. The first gives input length
and output room in low/high 16-bit halves, saturated at 65535. For BSD
scalar calls room is four. Word two records errno + 1 in bits 0–7, bytes
delivered in 8–10, client/scalar/oversize/missing data/descriptor fault in
11–15, calls and successful scalar transfers modulo 256 in 16–23 and 24–31.
Oversize and descriptor failures use EINVAL and EFAULT here while the outer
method retains its IOReturn. Unassociated GET 1/4/103 ENOENT still reaches
the caller. It no longer crowds out other failures in `wlan_errors`.

BlueTool had disable 0, bootout 5, board bootstrap 0, a listener error,
no bluetoothd kickstart, stock enable 0 and stock bootstrap 5. Exit 5
alone cannot establish Mach port ownership. The reference install and
plist select the board listener without restoring stock. This profile
recreates Data on every boot. Seed the system launchd override before
first use, keep one H4 starter and one resident MachServices job, and
never re-enable stock on failed handoff. A failed listener is unloaded.

## Next device check after review

1. On the first boot check board bootstrap and bluetoothd kickstart, XPC
   peer, TTY open and HCI scan reports. A resumed listener alone is insufficient.
2. Open Wi-Fi settings with power on. Check `wlan_cc`, GET 19 and the
   first non-ENOENT failures. Confirm UI scan, GET 11, populated networks
   and a real association. No scan after a valid GET 51 is a separate finding.
3. Run 157 recorded only GMEM requested and emitted. Use `sudo /var/ab s`
   and `sudo /var/ab g` separately on the new paired desktop. Repeat the
   same Search and rounded button test within 30 seconds of each command.
   Compare request and 1x emission bits. Auto routing resumes on expiry.
   The disposable administrator uses a known test default. Do not reuse it.

## Offline reproduction

Use local copies of the pinned framework, sqlsec c0d3d987, prepared
Ath12k sources and matching Ethernet fixture. No deployment is required.

```sh
python3 -B tests/yoga-launch-policy.py "$core"
python3 -B tests/yoga-wifi-ethernet.py --sql "$sql" --fixture "$fixture"
python3 -B tests/yoga-wifi-board.py --sql "$sql" --ath "$ath"
python3 -B tests/yoga-wireless-helpers.py --stage "$sql" "$ath"
sh package/yoga-wireless/test-bluetooth.sh
python3 -B tests/yoga-worker.py
python3 -B tests/yoga-native-io-summary.py
```
