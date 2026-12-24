#!/bin/sh
# SPDX-License-Identifier: MIT
# One selection at a time. Existing allocations and devices keep their layout.
set -eu
file=/Library/Preferences/org.unixnu.yoga.ws-route
scope="WindowServer 30 s"
case "${1-}" in
    s|sysmem) route=sysmem ;;
    g|gmem)   route=gmem ;;
    u|t|ut)   route=$1; scope="WindowServer allocations or descriptor copies for 30 s" ;;
    b|e|f|c|bc|m|bcm) route=$1; scope="new supported app processes launched within 60 s" ;;
    wb|we|wf|wc|wbc|wm|wbcm) route=$1; scope="new WindowServer within 60 s. Log out and back in now" ;;
    a|auto) /bin/rm -f "$file"; echo 'Auto on next launch. Restart the tested process to reset.'; exit 0 ;;
    *) echo 'Use sudo /var/ab s|g|u|t|ut|b|e|f|c|bc|m|bcm|wb|we|wf|wc|wbc|wm|wbcm|a' >&2; exit 2 ;;
esac
tmp=$(/usr/bin/mktemp "$file.XXXXXX")
trap '/bin/rm -f "$tmp"' EXIT
printf '%s\n' "$route" > "$tmp"
/bin/chmod 644 "$tmp"
/bin/mv -f "$tmp" "$file"
echo "$route requested for $scope"
