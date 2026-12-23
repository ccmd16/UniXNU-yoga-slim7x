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
python3 -B - <<'PY'
import runpy
from pathlib import Path
jobs = runpy.run_path('../yoga-wifi/supplicant.py')
for starter in (False, True):
    label = jobs['BT_LABEL'] + ('.start' if starter else '')
    jobs['bt_job'](Path(label+'.plist'), starter=starter)
PY
