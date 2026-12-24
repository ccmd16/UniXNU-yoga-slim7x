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
    b|e|f|c|bc|m|bcm) route=$1; scope="new supported app processes launched within 300 s" ;;
    wb|we|wf|wc|wbc|wm|wbcm) route=$1; scope="new WindowServer within 300 s" ;;
    a|auto) /bin/rm -f "$file"; echo 'Auto on next launch. Restart the tested process to reset.'; exit 0 ;;
    *) echo 'Use sudo /var/ab s|g|u|t|ut|b|e|f|c|bc|m|bcm|wb|we|wf|wc|wbc|wm|wbcm|a' >&2; exit 2 ;;
esac
tmp=$(/usr/bin/mktemp "$file.XXXXXX")
trap '/bin/rm -f "$tmp"' EXIT
printf '%s\n' "$route" > "$tmp"
/bin/chmod 644 "$tmp"
/bin/mv -f "$tmp" "$file"
echo "$route requested for $scope"
case "$route" in
    w*)
        # Print a manual, service-scoped option only for the actual running
        # compositor. Arming the experiment never ends the login session.
        echo 'Save all work first. Restarting WindowServer ends the GUI session and can leave a black screen.'
        job=system/com.apple.WindowServer
        pid=$(/bin/launchctl print "$job" 2>/dev/null |
              /usr/bin/awk '$1=="pid" && $2=="=" && $3~/^[0-9]+$/ {print $3; exit}')
        if [ -n "$pid" ] && [ "$(/bin/ps -p "$pid" -o comm= 2>/dev/null | /usr/bin/awk -F/ '{print $NF}')" = WindowServer ]; then
            echo "Current WindowServer PID $pid. To request a fresh process now, run manually"
            echo "sudo /bin/launchctl kickstart -kp $job"
            echo 'After login check the PID has changed with /usr/bin/pgrep -x WindowServer'
        else
            echo 'Could not verify a running WindowServer service. Log out and back in within 300 s.'
            echo "To check the service run sudo /bin/launchctl print $job"
        fi
        echo 'An unchanged process keeps its old settings. Clear the request with sudo /var/ab a.'
        ;;
esac
