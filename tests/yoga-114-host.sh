#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from the device root with the pinned snap-i2c-hid/src as argument.
set -eu
hid=${1:?pass snap-i2c-hid/src}
test -f "$hid/hid-keyboard.h"
export CXX=${CXX:-clang++}
d=$(mktemp -d)
trap 'rm -rf -- "$d"' EXIT
flags=(-std=c++17 -O2 -Wall -Wextra -Werror)
for t in yoga-led-pump yoga-flush-pool yoga-xr10-raw yoga-xr10-dense-latency yoga-xr10-transfer yoga-xr10 yoga-data-telemetry yoga-dpu-evidence; do
    "$CXX" "${flags[@]}" -pthread -Ipackage/yoga-usb tests/"$t".cpp -o "$d/$t"
    "$d/$t"
done
lab=package/yoga-input-lab
for f in IOKit/{IOService,IOWorkLoop,hidevent/IOHIDEventService,hid/IOHIDDeviceKeys,hid/IOHIDKeys}.h \
         libkern/c++/{OSBoolean,OSDictionary,OSString}.h mach/mach_time.h; do
    mkdir -p "$d/${f%/*}"
    touch "$d/$f"
done
"$CXX" "${flags[@]}" -DYOGA_RELATIVE_EVENT_HOST_MODEL -I"$d" -I"$lab" -I"$hid" \
    -include tests/yoga-relative-event-iokit-model.h tests/yoga-native-relative-event.cpp \
    "$lab/YogaNativeEventPointer.cpp" -o "$d/key"
"$d/key"
python3 -B tests/yoga-xr10-intervals.py
python3 -B tests/yoga-worker.py
