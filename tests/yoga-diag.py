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
    wdutil) echo "Interface Name : en0" ;;
    scutil) grep -qx 'show State:/Network/Interface/en0/AirPort' && echo '<dictionary> {' ;;
    ioreg) echo '+-o X1EEthernet'; echo '"YogaH4Ready" = Yes'
           echo '"IOClassNameOverride" = "IO80211Interface"'
           echo '"IOPrimaryInterface" = Yes' ;;
    log) [ "$1 $2 $3" = 'show --last 3m' ] || exit 66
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
    for name in 'id sysctl csrutil launchctl mount wdutil scutil ioreg log'.split():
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
        assert (work/'status').read_text().strip() == f'kern.yoga_bt_launch_result={(64<<24)|expected}'
        for field in ['fs_disabled=1','stock_disabled=1','last_exit=150','mach_name_listed=1',
                      'board_program=1' if board else '[job-board]\nrc=113','h4_ready=1','interface=1','primary=1','en0=1',
                      'present=1','airportd.scan_issue=4000','WiFiAgent.invalid_interface=1',
                      'bluetoothd.transport_issue=1','BlueTool.denied=1','YogaBlueTool.ipc_issue=1']:
            assert field in data, (field,data)
        for fragment in ('DO-NOT-COPY', 'secret123', 'hidden', 'NOT_FOR_REPORT', 'NW keepalive'):
            assert fragment not in data + run.stderr + run.stdout
        raw = data.split('[recent-3m output]\n')[1].splitlines()
        assert len(raw) == 150 and raw[-1] == 'time E YogaBlueTool[4] bootstrap failed'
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
            assert 'YogaBlueTool[4] bootstrap failed' in run.stdout and len(run.stdout) < 2048
        else:
            assert 'HCI error' not in run.stdout
        assert len(data) < 16384 and target.stat().st_mode & 0o777 == 0o600
        assert not list(volume.glob('.yoga-diag.*'))
        return target

    assert collect().parent == work and not volume.exists()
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
print("PASS 150 original log lines, password redaction, launchctl/CSR, same 24-bit summary and RAM fallback")
