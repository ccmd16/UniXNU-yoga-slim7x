#!/bin/sh
# SPDX-License-Identifier: MIT
# The existing WindowServer probe returns to auto 30 s after the last write.
set -eu
case "${1-}" in
    s|sysmem) route=sysmem ;;
    g|gmem)   route=gmem ;;
    *) echo 'Usage: sudo /var/ab s|g' >&2; exit 2 ;;
esac
file=/Library/Preferences/org.unixnu.yoga.ws-route
tmp=$(/usr/bin/mktemp "$file.XXXXXX")
trap '/bin/rm -f "$tmp"' EXIT
printf '%s\n' "$route" > "$tmp"
/bin/chmod 644 "$tmp"
/bin/mv -f "$tmp" "$file"
echo "$route requested for 30 s"
