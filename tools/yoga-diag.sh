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
photo=
trace=
cleanup() {
    if [ -n "$tmp" ]; then rm -f "$tmp"; fi
    if [ -n "$photo" ]; then rm -f "$photo"; fi
    if [ -n "$trace" ]; then rm -f "$trace"; fi
    if [ -n "$detail" ]; then rm -f "$detail"; fi
    if [ -n "$dest" ]; then rm -f "$dest"; fi
}
trap cleanup EXIT

detail=$(mktemp /private/var/yoga-diag.XXXXXX)
photo=$(mktemp /private/var/yoga-diag.XXXXXX)
# Keep original messages separate from the counters so message text cannot set bits.
# Never copy launchd environment blocks or raw IORegistry properties.
probe() {
    section=$1
    shift
    case "$section" in
        csr|launchctl-150|job-*) printf '\n[%s output]\n' "$section" >> "$detail" ;;
    esac
    printf '\n[%s]\n' "$section"
    { "$@" 2>&1 || printf '\n__probe_failed=%d\n' "$?"; } | awk -v tag="$section" -v report="$detail" -v photo="$photo" '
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
    BEGIN {
        rc=0
        split("WiFiAgent BlueTool YogaBlueTool bluetoothd airportd", names, " ")
    }
    # One file ring and one error selection per producer. Preserve the
    # first two errors even when the last four are thousands of lines later.
    function retain(p, msg, bad, ipc, hung,    k) {
        if (length(msg)>4096) msg=substr(msg,1,3060) " ... " substr(msg,length(msg)-1023)
        ring[p,lines[p]++ % 24]=msg
        if (bad) {
            k=++errors[p]
            if (k<=2) first[p,k]=msg
            tail[p,k%4]=msg
            if (ipc) ipcLine[p]=msg
        }
        if (hung) stalled=msg
    }
    function show(p,msg,screen) {
        if (!length(msg) || shown[p,msg]++) return
        print msg >> report
        if (screen) print msg >> photo
    }
    function dump(p,    n,i,h) {
        n=errors[p]+0
        h="[" p "] errors=" n " matched=" (lines[p]+0)
        print h >> report
        print h >> photo
        for (i=1;i<=2 && i<=n;i++) show(p,first[p,i],1)
        for (i=(n>6?n-3:3);i<=n;i++) show(p,tail[p,i%4],1)
        show(p,ipcLine[p],1)
        if (p=="airportd") show(p,stalled,1)
        for (i=(lines[p]>24?lines[p]-24:0);i<lines[p];i++)
            show(p,ring[p,i%24],!n && i==lines[p]-1)
    }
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
        # Report presence and numeric transport state only. Never print
        # addresses, device names or the rest of the chosen properties.
        if (tag=="io-chosen" && /"mac-address-bluetooth0" = <[0-9a-fA-F]+>/) found["bt_address"]=1
        if (tag=="io-bt-dt" && /"local-mac-address" = <[0-9a-fA-F]+>/) found["bt_address"]=1
        if (tag=="io-bt-dt" && /"transport-encoding" = <01000000>/) found["h4_encoding"]=1
        if (tag=="io-controller" && /"power" = [0-9]+[[:space:]]*$/) power=$NF+0
        if (/"IOClassNameOverride" = "IO80211Controller"/) found["controller"]=1
        if (/"IOClassNameOverride" = "IO80211Interface"/) found["interface"]=1
        if (tag=="io-en0" && /"IOPrimaryInterface"[[:space:]]*=/) {
            found["primary_present"]=1
            if (/[=][[:space:]]*(Yes|true|1)[[:space:]]*$/) found["primary"]=1
            else if (/[=][[:space:]]*(No|false|0)[[:space:]]*$/) found["primary_false"]=1
        }
        if (/"IOInterfaceNamePrefix" = "en"/) found["prefix_en"]=1
        if (/"IOUserClientClass" = "X1EWifiUserClient"/) found["client"]=1
        if (/"BSD Name" = "en0"/) found["en0"]=1
        if (/"YogaH4Ready" = (Yes|true|1)$/) found["h4_ready"]=1
    }
    tag=="airport-key" && /<dictionary>/ {found["present"]=1}
    tag=="airport-setup" && /Setup:\/Network\/Service\/[^/ ]+\/AirPort/ {services++}
    tag=="wdutil" && /Interface Name[ \t]*:[ \t]*en0([ \t]|$)/ {found["en0"]=1}
    tag=="since-boot" {
        if (!match($0,/(^|[[:space:]])(airportd|WiFiAgent|bluetoothd|YogaBlueTool|BlueTool)\[/)) next
        p=substr($0,RSTART,RLENGTH-1)
        sub(/^[[:space:]]/,"",p)
        m=tolower($0)
        hung=(p=="airportd" && m~/grunloop health check not alive/)
        if (hung) counts["airportd.stalled"]++
        ipc=(m~/mach|xpc|bootstrap/)
        bad=(hung || m~/error|fail|denied|invalid|not permitted|not privileged|not authorized|timed? ?out|not found|refused|interrupt|unavailable|fault|did not find|not a valid|could not|cannot|not allowed/)
        if (bad || ipc || m~/scan|80211|bluetool|wifi network interface added/)
            retain(p,redact($0),bad,ipc,hung)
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
        if (tag=="since-boot") for (i=1;i<=5;i++) dump(names[i])
        if (tag=="io-en0" && !found["primary_present"]) print "primary_missing=1"
        if (tag=="airport-setup") print "airport_services=" (services+0)
        if (tag=="io-controller" || tag=="io-hci-client") print "hci_node=" (found["node"]+0)
        if (tag=="io-bt-dt" || tag=="io-chosen") print "bt_address_present=" (found["bt_address"]+0)
        if (tag=="io-controller" && length(power)) print "hci_power=" power
        print "rc=" rc
        if (length(last)) print "last_exit=" last
        for(k in found) print k "=1"
        for(k in counts) print k "=" counts[k]
    }'
}
sample_main() {
    # sample writes a complete report to a private RAM file. Keep only
    # the first main-thread branch, never the binary image list or paths.
    trace=$(mktemp /private/var/yoga-diag.XXXXXX)
    rc=0
    sample airportd 1 -file "$trace" >/dev/null 2>&1 || rc=$?
    awk -v rc="$rc" '
        BEGIN {print "[airportd main thread] sample_rc=" rc}
        /^Call graph:/ {graph=1; next}
        /^(Total number|Sort by|Binary Images|Analysis of sampling)/ {graph=0}
        graph && /Thread_[^[:space:]]+/ {
            if (main) exit
            main=tolower($0)~/com\.apple\.main-thread|main thread|thread_0([[:space:]]|$)/
            next
        }
        graph && main && match($0, /[0-9]+[[:space:]]+[^[:space:]].* \(in /) {
            frame=substr($0,RSTART)
            sub(/[[:space:]]+\(in .*/, "", frame)
            sub(/^[0-9]+[[:space:]]+/, "", frame)
            if (frame~/\/|password|passphrase|secret|0x[0-9a-fA-F]+/) next
            if (!seen[frame]++) frames[++n]=substr(frame,1,120)
        }
        END {
            if (!n) print "No symbolized main-thread frames available"
            for (i=1;i<=n;i++)
                if (i<=2 || i>n-10 || (i<=n-10 && frames[i]~/80211|[Ww]i[Ff]i|RunLoop|[Xx][Pp][Cc]|IOConnect|[Ll]ock|[Ww]ait/ && extra++<4))
                    print i,frames[i]
        }' "$trace" >> "$photo"
    rm -f "$trace"
    trace=
}
# Do not let an unresponsive Wi-Fi daemon hold up the rest of the report.
wifi_info() {
    wdutil info &
    child=$!
    for tick in 1 2 3 4 5; do
        if ! kill -0 "$child" 2>/dev/null; then wait "$child"; return $?; fi
        sleep 1
    done
    if kill -0 "$child" 2>/dev/null; then
        kill -KILL "$child" 2>/dev/null || :
        wait "$child" 2>/dev/null || :
        return 124
    fi
    wait "$child"
}

{
    echo 'Yoga wireless summary v2'
    probe csr csrutil status
    probe launchctl-150 launchctl error 150
    probe overrides launchctl print-disabled system
    probe job-stock launchctl print system/com.apple.BlueTool
    probe job-board launchctl print system/org.unixnu.yoga.bluetool
    probe job-host launchctl print system/com.apple.bluetoothd
    probe io-wifi ioreg -r -l -w0 -d 1 -c X1EEthernet
    probe io-en0 ioreg -r -l -w0 -d 1 -c X1EWifiInterface
    probe io-bt ioreg -r -l -w0 -d 1 -n bluetooth
    probe io-chosen ioreg -p IODeviceTree -r -l -w0 -d 1 -n chosen
    probe io-bt-dt ioreg -p IODeviceTree -r -l -w0 -d 1 -n bluetooth
    probe io-controller ioreg -r -l -w0 -d 1 -c IOBluetoothHCIController
    probe io-hci-client ioreg -r -l -w0 -d 1 -c IOBluetoothHCIUserClient
    if [ -c /dev/cu.BLTH ]; then echo 'tty_present=1'; else echo 'tty_present=0'; fi
    printf 'show State:/Network/Interface/en0/AirPort\n' | probe airport-key scutil
    printf 'list Setup:/Network/Service/.*/AirPort\n' | probe airport-setup scutil
    probe since-boot /usr/bin/log show --last boot --style compact --info --predicate \
        'process IN {"airportd", "WiFiAgent", "bluetoothd", "BlueTool", "YogaBlueTool"}'
} > "$tmp"
if grep -q '^airportd\.stalled=' "$tmp"; then
    sample_main
fi
probe wdutil wifi_info >> "$tmp"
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
    section=="[since-boot]" {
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
awk '/^\[airportd main thread\]/ {keep=1} keep' "$photo" >> "$tmp"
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
    awk '
        /^\[.* output\]$/ {exit}
        /^\[/ {section=$0}
        /^(state_|fs_|h4_ready=|h4_encoding=|bt_address_present=|hci_node=|hci_power=|tty_present=|board_program=|mach_name_listed=|last_exit=|stock_disabled=|interface=|primary[_=]|airport_services=|controller=|en0=|rc=[1-9])/ {print section, $0}
    ' "$tmp"
    cat "$photo"
    echo "$tmp"
    tmp=
fi
