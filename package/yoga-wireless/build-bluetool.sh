#!/bin/sh
# SPDX-License-Identifier: MIT
# Package only. Never install or change launchd configuration here.
set -eu
test "$#" -eq 1
dir=$(dirname "$0")
out=$1
mkdir -p "$out"
xcrun --sdk macosx clang -target arm64e-apple-macos26.0 -isysroot "$(xcrun --sdk macosx --show-sdk-path)" \
    -fblocks -O2 -Wall -Wextra -Werror -fstack-protector-strong "$dir/YogaBlueTool.c" \
    -framework IOKit -framework CoreFoundation -framework Security -o "$out/yoga-bluetool"
codesign -f -s - --pagesize 4096 --digest-algorithm sha256 --identifier org.unixnu.yoga.bluetool "$out/yoga-bluetool"
codesign --verify --strict "$out/yoga-bluetool"
for job in org.unixnu.yoga.bluetool.plist org.unixnu.yoga.bluetool.start.plist; do
    plutil -lint "$dir/$job"
    cp "$dir/$job" "$out/"
done
