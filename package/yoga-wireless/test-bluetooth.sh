#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
output=$(mktemp "${TMPDIR:-/tmp}/yoga-bt.XXXXXX")
trap 'rm -f "$output"' EXIT
"${CC:-clang}" -std=c11 -Wall -Wextra -Werror -O2 -I. \
    X1EGeniUart.c X1EQcaBt.c YogaBtH4.c test-bluetooth.c -o "$output"
"$output"
python3 -B ../../tests/yoga-bluetooth-host.py
sh -n build-bluetool.sh
python3 -B -c 'import plistlib; j=plistlib.load(open("org.unixnu.yoga.bluetool.plist","rb")); assert j["RunAtLoad"] and not j.get("KeepAlive") and "MachServices" not in j and j["ProgramArguments"]==["/private/var/ngpu/Wireless/BlueTool","--start"]'
