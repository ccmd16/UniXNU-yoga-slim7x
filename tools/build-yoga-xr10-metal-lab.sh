#!/bin/bash
# SPDX-License-Identifier: MIT
# Opt-in compile only. This script never runs the resulting Metal binary.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
if [[ "${1:-}" == --object-only ]]; then
    output=${2:-"$root/build/yoga-xr10-metal-lab.o"}
    mkdir -p "$(dirname "$output")"
    "${CLANG:-clang}" -target arm64e-apple-macos14 -ffreestanding -std=gnu17 \
        -fobjc-arc -O2 -Wall -Wextra -Werror -DYOGA_METAL_HOST_SYNTAX_ONLY \
        -I"$root/tests/yoga-metal-lab" -c "$root/tools/yoga-xr10-metal-lab.m" -o "$output"
    printf 'Built declaration-harness object %s (not linked or runnable)\n' "$output"
    exit
fi
output=${1:-"$root/build/yoga-xr10-metal-lab"}
mkdir -p "$(dirname "$output")"
xcrun --sdk macosx clang -arch arm64 -mmacosx-version-min=13.0 -O2 -Wall -Wextra -Werror \
    -fobjc-arc -framework AppKit -framework Metal -framework QuartzCore \
    "$root/tools/yoga-xr10-metal-lab.m" -o "$output"
printf 'Built %s (not run)\n' "$output"
