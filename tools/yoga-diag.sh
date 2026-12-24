#!/bin/sh
# SPDX-License-Identifier: MIT
# Local report with bounded source lines. Only the existing bit mask goes to XNU.
set -eu
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
umask 077
if [ "$(id -u)" != 0 ]; then echo 'Use sudo /var/diag' >&2; exit 1; fi
volume=/Volumes/UNIXNU_DATA
tmp=$(mktemp /private/var/yoga-diag.XXXXXX)
dest=
detail=
cleanup() {
    if [ -n "$tmp" ]; then rm -f "$tmp"; fi
    if [ -n "$detail" ]; then rm -f "$detail"; fi
    if [ -n "$dest" ]; then rm -f "$dest"; fi
}
trap cleanup EXIT

detail=$(mktemp /private/var/yoga-diag.XXXXXX)
# Keep original messages separate from the counters so message text cannot set bits.
# Never copy launchd environment blocks or raw IORegistry properties.
probe() {
    section=$1
    shift
    case "$section" in
        csr|launchctl-150|job-*|recent-3m) printf '\n[%s output]\n' "$section" >> "$detail" ;;
    esac
    printf '\n[%s]\n' "$section"
    { "$@" 2>&1 || printf '\n__probe_failed=%d\n' "$?"; } | awk -v tag="$section" -v report="$detail" '
    # Handle quoted values (including spaces and escapes), JSON and repeated
    # assignments without deleting surrounding error codes or message text.
    function redact(s,    out,q,n) {
        out=""
        while (match(tolower(s), /(^|[^[:alnum:]_])(password|passwd|passphrase|passcode|pwd|psk|pin|secret|private_key_passwd|wep_key[0-3]?)["\047]?[[:space:]]*[:=][[:space:]]*/)) {
            n=RSTART+RLENGTH-1
            out=out substr(s,1,n) "<redacted>"
            s=substr(s,n+1)
            q=substr(s,1,1)
            if (q=="\"" || q=="\047") {
                for (n=2; n<=length(s); n++) {
                    if (substr(s,n,1)=="\\") n++
                    else if (substr(s,n,1)==q) break
                }
                s=substr(s,n+1)
            } else sub(/^[^,;[:space:]}\]]+/, "", s)
        }
        return out s
    }
    BEGIN { rc=0 }
    /^__probe_failed=[0-9]+$/ {rc=substr($0,16)+0; next}
    tag=="csr" || tag=="launchctl-150" {print redact($0) >> report}
    tag=="csr" {
        if (/System Integrity Protection status:/) {
            if (/Custom Configuration/) found["custom"]=1
            else if (/status: enabled/) found["enabled"]=1
            else if (/status: disabled/) found["disabled"]=1
        }
        if (/Filesystem Protections:[[:space:]]*disabled/) found["fs_disabled"]=1
        if (/Filesystem Protections:[[:space:]]*enabled/) found["fs_enabled"]=1
    }
    tag=="launchctl-150" && /System Integrity Protection/ {found["sip"]=1}
    tag=="overrides" && /"com\.apple\.BlueTool"[ \t]*=>/ {
        if (/=>[ \t]*disabled/) found["stock_disabled"]=1
        if (/=>[ \t]*enabled/) found["stock_enabled"]=1
    }
    tag~/^job-/ {
        if ($0~/^[[:space:]]*(state|program|path|pid|runs|active count|last exit code|last terminating signal|last exit reason|reason|type|domain|endpoints|active|port|service name)[[:space:]]*=/ ||
            $0~/^[[:space:]]*"?com\.apple\.BlueTool"?[[:space:]]*(=>|=)/ ||
            tolower($0)~/^(bad request|could not find service|could not find domain|operation not permitted|permission denied|error|service not found)/)
            print redact($0) >> report
        if ($1=="state" && $2=="=" && $3~/^(running|waiting|exited|spawned)$/) found["state_" $3]=1
        if ($1=="state" && $3=="not" && $4=="running") found["state_stopped"]=1
        if ($1=="last" && $2=="exit" && $3=="code" && $4=="=" && $5~/^[0-9][0-9]?[0-9]?$/) last=$5+0
        if ($1=="program" && $3=="/usr/sbin/BlueTool") found["apple_program"]=1
        if ($1=="program" && $3=="/private/var/ngpu/Wireless/BlueTool") found["board_program"]=1
        if ($1=="endpoints") endpoints=1
        if (endpoints && $1=="}") endpoints=0
        if (endpoints && /"com\.apple\.BlueTool"/) found["mach_name_listed"]=1
    }
    tag~/^io-/ {
        if (/\+-o /) found["node"]=1
        if (/"IOClassNameOverride" = "IO80211Controller"/) found["controller"]=1
        if (/"IOClassNameOverride" = "IO80211Interface"/) found["interface"]=1
        if (/"IOPrimaryInterface" = (Yes|true|1)$/) found["primary"]=1
        if (/"IOInterfaceNamePrefix" = "en"/) found["prefix_en"]=1
        if (/"IOUserClientClass" = "X1EWifiUserClient"/) found["client"]=1
        if (/"BSD Name" = "en0"/) found["en0"]=1
        if (/"YogaH4Ready" = (Yes|true|1)$/) found["h4_ready"]=1
    }
    tag=="airport-key" && /<dictionary>/ {found["present"]=1}
    tag=="wdutil" && /Interface Name[ \t]*:[ \t]*en0([ \t]|$)/ {found["en0"]=1}
    tag=="recent-3m" {
        p=""
        if (/ airportd\[/) p="airportd"
        else if (/ WiFiAgent\[/) p="WiFiAgent"
        else if (/ bluetoothd\[/) p="bluetoothd"
        else if (/ YogaBlueTool\[/) p="YogaBlueTool"
        else if (/ BlueTool\[/) p="BlueTool"
        m=tolower($0)
        # The process predicate is enforced by log show. The original prefix
        # can vary across releases, so preserve matches even without a tag.
        if (m~/error|fail|denied|invalid|scan|80211|bluetool|mach|xpc|not permitted|not privileged|timed? ?out|not found|refused|interrupt|unavailable|fault/) {
            msg=redact($0)
            if (length(msg)>4096) msg=substr(msg,1,3060) " ... " substr(msg,length(msg)-1023)
            ring[total % 150]=msg
            total++
        }
        if (!length(p)) next
        if (m~/successfully created cwfapple80211/) counts[p ".created"]++
        if (m~/wifi network interface added/) counts[p ".added"]++
        if (m~/did not find matching wifi interface/) counts[p ".no_match"]++
        if (m~/failed to match cached/) counts[p ".cache_miss"]++
        if (m~/not a valid 80211/) counts[p ".invalid_interface"]++
        if (m~/denied|not permitted|not privileged|unauthorized/) counts[p ".denied"]++
        if (m~/timed? ?out/) counts[p ".timeout"]++
        if (m~/invalid|fail|error|fault|unavailable|not found|refused|interrupt|denied/) {
            k=(m~/scan/?"scan":m~/mach|xpc|bootstrap/?"ipc":m~/tty|hci|blth/?"transport":m~/interface|80211/?"interface":"other")
            counts[p "." k "_issue"]++
        }
    }
    END {
        for (i=(total>150 ? total-150 : 0); i<total; i++) print ring[i % 150] >> report
        print "rc=" rc
        if (length(last)) print "last_exit=" last
        for(k in found) print k "=1"
        for(k in counts) print k "=" counts[k]
    }'
}
{
    echo 'Yoga wireless summary v1'
    probe csr csrutil status
    probe launchctl-150 launchctl error 150
    probe overrides launchctl print-disabled system
    probe job-stock launchctl print system/com.apple.BlueTool
    probe job-board launchctl print system/org.unixnu.yoga.bluetool
    probe job-host launchctl print system/com.apple.bluetoothd
    probe io-wifi ioreg -r -l -w0 -d 1 -c X1EEthernet
    probe io-en0 ioreg -r -l -w0 -d 1 -c X1EWifiInterface
    probe io-bt ioreg -r -l -w0 -d 1 -n bluetooth
    if [ -c /dev/cu.BLTH ]; then echo 'tty_present=1'; else echo 'tty_present=0'; fi
    printf 'show State:/Network/Interface/en0/AirPort\n' | probe airport-key scutil
    probe wdutil wdutil info
    probe recent-3m /usr/bin/log show --last 3m --style compact --info --predicate \
        'process IN {"airportd", "WiFiAgent", "bluetoothd", "BlueTool", "YogaBlueTool"}'
} > "$tmp"
# Persist only a 24-bit allowlist through the existing root-only diagnostic
# endpoint. The next ordinary heartbeat carries the latest sample.
bits=$(awk '
    BEGIN {b=1}
    /^\[/ {section=$0; next}
    function mark(i) {seen[i]=1}
    section=="[csr]" && /^custom=1$/ {mark(1)}
    /^fs_disabled=1$/ {mark(2)}
    section=="[job-stock]" && /^rc=0$/ {mark(3)}
    section=="[job-board]" && /^rc=0$/ {mark(4)}
    section=="[job-board]" && /^state_running=1$/ {mark(5)}
    section=="[job-host]" && /^state_running=1$/ {mark(6)}
    /^tty_present=1$/ {mark(7)}
    /^controller=1$/ {mark(8)}
    /^interface=1$/ {mark(9)}
    /^primary=1$/ {mark(10)}
    /^h4_ready=1$/ {mark(11)}
    section=="[wdutil]" && /^en0=1$/ {mark(12)}
    /^present=1$/ {mark(13)}
    section=="[recent-3m]" {
        if (/\.created=/) mark(14)
        if (/\.added=/) mark(15)
        if (/\.no_match=/) mark(16)
        if (/\.cache_miss=/) mark(17)
        if (/\.invalid_interface=/) mark(18)
        if (/^(airportd|WiFiAgent)\.scan_issue=/) mark(19)
        if (/^(bluetoothd|BlueTool|YogaBlueTool)\.ipc_issue=/) mark(20)
        if (/^(bluetoothd|BlueTool|YogaBlueTool)\.transport_issue=/) mark(21)
        if (/\.denied=/) mark(22)
        if (/^rc=0$/) mark(23)
    }
    END {for (i in seen) b+=2^i; printf "%d",b}
' "$tmp")
if sysctl -w "kern.yoga_bt_launch_result=$(((64 << 24) | bits))" >/dev/null 2>&1; then
    echo "diag_bits=$bits submitted. Allow a heartbeat before shutdown."
else
    echo "diag_bits=$bits reporting unavailable." >&2
fi
# On RAM-Data builds the boot transport may expose no mounted exFAT volume.
# Never create a lookalike mountpoint or mount a raw boot device.
printf '\ndiag_bits=%s\n' "$bits" >> "$tmp"
cat "$detail" >> "$tmp"
out=$volume/yoga-diag.txt
if mount | grep -Fq " on $volume (exfat," &&
   [ -f "$volume/UniXNU/macos-27.3-26C5035r/kernel-boot-log.bin" ] &&
   [ ! -L "$out" ] && [ ! -d "$out" ] &&
   dest=$(mktemp "$volume/.yoga-diag.XXXXXX") &&
   cat "$tmp" > "$dest" && mv -f "$dest" "$out" && cmp -s "$tmp" "$out"; then
    dest=
    echo "$out"
else
    echo 'UNIXNU_DATA unavailable. RAM only. Photograph before shutdown.' >&2
    # Keep the full local report in RAM. Show only key observations and
    # one recent diagnostic per process in the terminal.
    awk '
        /^\[.* output\]$/ {raw=1; logs=($0=="[recent-3m output]"); next}
        !raw && /^(diag_bits=|state_|fs_|h4_ready=|tty_present=|board_program=|mach_name_listed=|last_exit=|stock_disabled=|interface=|primary=|en0=|rc=[1-9])/ {print section, $0}
        !raw && /^\[/ {section=$0}
        logs && match($0, /(airportd|WiFiAgent|bluetoothd|YogaBlueTool|BlueTool)\[/) {
            last[substr($0,RSTART,RLENGTH)] = substr($0,1,240)
        }
        END {for (p in last) print last[p]}
    ' "$tmp"
    echo "$tmp"
    tmp=
fi
