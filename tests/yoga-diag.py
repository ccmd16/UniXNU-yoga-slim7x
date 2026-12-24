#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the shipped shell pipeline against synthetic tools and a temporary volume."""
from pathlib import Path
import subprocess
import tempfile

script = (Path(__file__).resolve().parents[1] / "tools/yoga-diag.sh").read_text()
stub = r'''#!/bin/sh
[ "$(basename "$0")" = id ] || echo "private password=DO-NOT-COPY alice@example.com 11:22:33:44:55:66"
case "$(basename "$0")" in
    id) echo 0 ;;
    sysctl) [ "$1" = "-w" ] && echo "$2" > status ;;
    csrutil) echo "System Integrity Protection status: unknown (Custom Configuration)."
             printf 'Filesystem Protections:\tdisabled\n' ;;
    launchctl) case "$1 $2" in
        "print system/com.apple.BlueTool") echo 'state = running'
          echo 'pid = 419'; echo 'environment = {'; echo 'NOT_FOR_REPORT => private'; echo '}'
          echo 'endpoints = {'; echo '"com.apple.BlueTool" = {'; echo 'last exit code = 150' ;;
        "print system/org.unixnu.yoga.bluetool") [ -f board ] || { echo 'Could not find service "org.unixnu.yoga.bluetool" in domain for system' >&2; exit 113; }
          echo 'state = running'; echo 'program = /private/var/ngpu/Wireless/BlueTool' ;;
        "print-disabled system") echo '"com.apple.BlueTool" => disabled' ;;
        "error 150") echo 'Operation not permitted while System Integrity Protection is engaged' ;;
    esac ;;
    mount) if [ -f mounted ]; then echo "/dev/diskT on $PWD/UNIXNU_DATA (exfat, local)"; fi ;;
    wdutil) if [ -f slow ]; then exec sleep 30; fi
            echo "Interface Name : en0" ;;
    scutil) read -r request
        case "$request" in
            "show State:/Network/Interface/en0/AirPort") echo '<dictionary> {' ;;
            "list Setup:/Network/Service/.*/AirPort") echo 'subKey [0] = Setup:/Network/Service/NOT_FOR_REPORT/AirPort' ;;
        esac ;;
    sample) [ "$1 $2 $3" = 'airportd 1 -file' ] || exit 65
        touch sampled
        [ ! -f refused ] || exit 77
        cat > "$4" <<'STACK'
Process: airportd [130]
Call graph:
    938 Thread_12: unrelated
    + 938 NOT_FOR_REPORT  (in airportd) + 0
    938 Thread_9  DispatchQueue_1: com.apple.main-thread  (serial)
    + 938 start  (in dyld) + 0
    +   938 CFRunLoopRun  (in CoreFoundation) + 8
    +     938 IOConnectCallMethod  (in IOKit) + 32
    +       938 mach_msg2_trap  (in libsystem_kernel.dylib) + 8
    938 Thread_99: unrelated
    + 938 NOT_FOR_REPORT  (in airportd) + 0
Binary Images:
    NOT_FOR_REPORT
STACK
        ;;
    ioreg) case "$*" in
           *-n\ chosen) echo '"mac-address-bluetooth0" = <AABBCCDDEEFF>'; exit 0 ;;
           *IODeviceTree*bluetooth) echo '"local-mac-address" = <AABBCCDDEEFF>'; echo '"transport-encoding" = <01000000>'; exit 0 ;;
           *IOBluetoothHCIController) echo '+-o IOBluetoothHCIController'; echo '"power" = 0'; exit 0 ;;
           *IOBluetoothHCIUserClient) exit 0 ;;
           esac
           echo '+-o X1EEthernet'; echo '"YogaH4Ready" = Yes'
           echo '"IOClassNameOverride" = "IO80211Interface"'
           if [ -f missing ]; then exit 0; fi
           if [ -f inactive ]; then echo '"IOPrimaryInterface" = No'; else printf '"IOPrimaryInterface" = Yes  \n'; fi ;;
    log) [ "$1 $2 $3" = 'show --last boot' ] || exit 66
         echo 'time E bluetoothd[3] bootstrap failed reason=1100'
         echo 'time E bluetoothd[3] xpc error: failed lookup'
         echo 'time E bluetoothd[3] XPC failure (origin) status=150'
         awk 'BEGIN {for (i=0;i<40;i++) print "time E bluetoothd[3] HCI failure id=" i}'
         if [ -f stall ]; then
             echo 'time I airportd[130:5c90] _healthCheckTimerHandler: gRunLoop Health check NOT alive, diff[603.83710]'
         fi
         awk 'BEGIN {for (i=0;i<4000;i++) print "time E airportd[9:7] scan failed ssid=test-ap password=DO-NOT-COPY code=" i}'
         echo 'time I airportd[9:7] NW keepalive'
         echo 'time E airportd[9:7] Error: invalid password, status=16; "PSK": "a hidden pass", passwd=secret123; reason=87'
         echo 'time E airportd[9:7] Mach returned 150. pwd="with \"quotes\" hidden" INVALID_REQUEST=7'
         echo 'time E WiFiAgent[1] not a valid 80211 interface alice@example.com'
         echo 'time E bluetoothd[2] HCI error 11:22:33:44:55:66'
         echo 'time E BlueTool[3] XPC denied fault'
         echo 'time E YogaBlueTool[4] bootstrap failed' ;;
esac
'''
with tempfile.TemporaryDirectory() as td:
    work = Path(td)
    volume = work / 'UNIXNU_DATA'
    for name in 'id sysctl csrutil launchctl mount wdutil scutil ioreg log sample'.split():
        cmd = work / name
        cmd.write_text(stub)
        cmd.chmod(0o755)
    local = script.replace('PATH=/', f'PATH={td}:/').replace('/usr/bin/log ', 'log ')
    local = local.replace('/Volumes/UNIXNU_DATA', str(volume)).replace('/private/var/yoga-diag.', td + '/yoga-diag.')
    local = local.replace('/dev/cu.BLTH', td + '/tty')

    def collect():
        run = subprocess.run(['/bin/sh', '-c', local], cwd=work, check=True,
                             text=True, capture_output=True, timeout=15)
        target = Path(run.stdout.splitlines()[-1])
        data = target.read_text()
        board = (work/'board').exists()
        expected = sum(1 << i for i in (0,1,2,3,9,10,11,12,13,18,19,20,21,22,23))
        if board:
            expected |= 48
        if (work/'slow').exists():
            expected &= ~(1<<12)
            assert '[wdutil]\nrc=124' in data and 'sample_rc=0' in data
        primary = "primary_missing=1" if (work/'missing').exists() else (
            "primary_false=1" if (work/'inactive').exists() else "primary=1")
        if primary != "primary=1":
            expected &= ~(1<<10)
        stalled = (work/'stall').exists()
        assert (work/'sampled').exists() == stalled
        if stalled:
            assert 'gRunLoop Health check NOT alive' in data and 'airportd.stalled=1' in data
            if (work/'refused').exists():
                assert 'sample_rc=77' in data and 'No symbolized' in data
            else:
                assert 'sample_rc=0' in data and '3 IOConnectCallMethod' in data and '4 mach_msg2_trap' in data
        else:
            assert 'sample_rc' not in data
        assert (work/'status').read_text().strip() == f'kern.yoga_bt_launch_result={(64<<24)|expected}'
        for field in ['fs_disabled=1','stock_disabled=1','last_exit=150','mach_name_listed=1',
                      'board_program=1' if board else '[job-board]\nrc=113','h4_ready=1','interface=1',primary,'rc=124' if (work/'slow').exists() else 'en0=1','airport_services=1',
                      'present=1','airportd.scan_issue=4000','WiFiAgent.invalid_interface=1',
                      'bluetoothd.transport_issue=41','BlueTool.denied=1','YogaBlueTool.ipc_issue=1']:
            assert field in data, (field,data)
        assert 'hci_node=0' in data and 'hci_node=1' in data and 'hci_power=0' in data
        assert data.count('bt_address=1') == 2 and 'h4_encoding=1' in data
        for fragment in ('AABBCCDDEEFF', 'DO-NOT-COPY', 'secret123', 'hidden', 'NOT_FOR_REPORT', 'NW keepalive'):
            assert fragment not in data + run.stderr + run.stdout
        for label in ('bluetoothd','airportd','BlueTool','YogaBlueTool','WiFiAgent'):
            assert f'[{label}] errors=' in data
        assert 'XPC failure (origin) status=150' in data and 'HCI failure id=20' in data
        assert 'HCI failure id=3\n' not in data
        for field in ('System Integrity Protection status: unknown (Custom Configuration).',
                      'Filesystem Protections:\tdisabled', 'state = running', 'pid = 419',
                      'last exit code = 150', '"com.apple.BlueTool" = {',
                      'Operation not permitted while System Integrity Protection is engaged',
                      'program = /private/var/ngpu/Wireless/BlueTool' if board else
                      'Could not find service "org.unixnu.yoga.bluetool" in domain for system',
                      'scan failed ssid=test-ap password=<redacted> code=3999',
                      'invalid password, status=16; "PSK": <redacted>, passwd=<redacted>; reason=87',
                      'Mach returned 150. pwd=<redacted> INVALID_REQUEST=7',
                      'WiFiAgent[1] not a valid 80211 interface alice@example.com',
                      'bluetoothd[2] HCI error 11:22:33:44:55:66',
                      'BlueTool[3] XPC denied fault', f'diag_bits={expected}'):
            assert field in data, field
        if target.parent == work:
            assert 'YogaBlueTool[4] bootstrap failed' in run.stdout and len(run.stdout) < 3072
            for text in ('bootstrap failed reason=1100','failed lookup','XPC failure (origin)',
                         'HCI failure id=37','HCI failure id=38','HCI failure id=39','HCI error 11:',
                         'code=0','code=3998','code=3999','status=16','INVALID_REQUEST=7'):
                assert text in run.stdout, (text, run.stdout)
            if stalled:
                assert 'NOT alive' in run.stdout and 'sample_rc=' in run.stdout
            else:
                assert 'code=1\n' in run.stdout
            assert 'code=3333' not in run.stdout and 'HCI failure id=36' not in run.stdout
        else:
            assert 'HCI error' not in run.stdout
        assert len(data) < 16384 and target.stat().st_mode & 0o777 == 0o600
        assert not list(volume.glob('.yoga-diag.*'))
        return target

    assert collect().parent == work and not volume.exists()
    (work/'stall').touch()
    (work/'inactive').touch()
    assert collect().parent == work
    (work/'refused').touch()
    (work/'missing').touch()
    assert collect().parent == work
    for name in ('inactive','refused','missing'):
        (work/name).unlink()
    (work/'slow').touch()
    assert collect().parent == work
    (work/'slow').unlink()
    (work / 'mounted').touch()
    journal = volume / 'UniXNU/macos-27.3-26C5035r/kernel-boot-log.bin'
    journal.parent.mkdir(parents=True)
    assert collect().parent == work
    journal.write_bytes(b'untouched')
    output = volume / 'yoga-diag.txt'
    output.symlink_to(journal)
    assert collect().parent == work
    output.unlink()
    (work/'board').touch()
    assert collect() == collect() == output and journal.read_bytes() == b'untouched'
print("PASS per-process boot errors, head/tail, IPC and stall retention, sample/denial, RAM and 24-bit summary")
