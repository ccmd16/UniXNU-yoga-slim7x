# SPDX-License-Identifier: MIT
# Windows PowerShell 5.1 or PowerShell 7. No real ports, PnP or registry I/O.
$ErrorActionPreference = 'Stop'
$temp = Join-Path ([IO.Path]::GetTempPath()) ('yoga-cdc-' + [guid]::NewGuid().ToString('N'))
. (Join-Path $PSScriptRoot '../tools/capture-yoga-cdc.ps1') -OutputDirectory $temp

function Assert-YogaTest($Condition, [string] $Message) {
    if (!$Condition) { throw "CDC test failed: $Message`n$lines" }
}

# Golden YA1 from the production C++ formatter. Exercise every split point.
$values = '000000000000001e 0000000000005602 0000001c00000020 0000000d0000000d 000100000008000d 0002000500080a0f 0000000000640001 000000000000116f 0000000000000b15 000000000e000046 000000000000069b 00000000000005c1 0000000000000170 0000000000000000 00000000000000ef 0000000000000081'
$frame = [Text.Encoding]::ASCII.GetBytes("$([char]30)YA1 012345ab $values$([char]31)")
Assert-YogaTest ($frame.Length -eq 286) 'YA1 size'
for ($cut=1; $cut -lt $frame.Length; $cut++) {
    $state = @{Pending=@{'012345ab'=5}; Tail=''; Replies=0; Session=2}
    $prefix = Read-YogaCdcReply $state $frame $cut 6
    $reply = Read-YogaCdcReply $state $frame[$cut..285] (286-$cut) 8
    Assert-YogaTest (!$prefix -and $reply -match 'LIVE id=012345ab session=2 rtt_ms=3 us=30 writer=86/2 ykb_state=32' -and
       $reply -match 'ykb_frames=28 edges=13/13 ykb_irq=13/8/0/1 ykb_arm=15/10/8/5/2 hold_ms=100' -and
       $reply -match 'mdss=21/11 gate=0x0e000046 copies=1691 changed=1473 unstable=368 confirmed=0 alias=239 unavailable=129') 'fragmented live status'
}
Assert-YogaTest (!(Read-YogaCdcReply $state $frame 286 9)) 'duplicate or stale ID'
$state.Pending['012345ab']=1
Assert-YogaTest (!(Read-YogaCdcReply $state $frame 286 5002)) 'late reply'
$state.Pending['012345ab']=5
$bad = $frame.Clone()
$bad[120]=27
Assert-YogaTest (!(Read-YogaCdcReply $state $bad 286 9)) 'non-hex data'
Assert-YogaTest ($state.Replies -eq 1) 'count matched replies only'

$direct = 'USB\VID_1209&PID_316D\YOGA-UNIXNU-CDC'
$control = 'USB\VID_1209&PID_316D&MI_00\7&12345&0&0000'
$other = 'USB\VID_1209&PID_316D\OTHER'
$present = $true
$parentId = $direct
$devices = @{}
function Get-PnpDevice([string]$InstanceId, [string]$Class, [switch]$PresentOnly) {
    if (!$PresentOnly) { throw 'expected present-only PnP request' }
    if ($InstanceId -eq $direct -and $present) {
        return [pscustomobject]@{InstanceId=$direct; Status='OK'}
    }
    if ($Class -eq 'Ports') {
        foreach ($key in $devices.Keys) { [pscustomobject]@{InstanceId=$key; Status='OK'} }
    }
}
function Get-PnpDeviceProperty([string]$InstanceId, [string]$KeyName) {
    if ($InstanceId -ne $control -or $KeyName -ne 'DEVPKEY_Device_Parent') { throw 'unexpected parent lookup' }
    return [pscustomobject]@{Data=$parentId}
}
function Get-ItemProperty([string]$LiteralPath, [string]$Name, [string]$ErrorAction) {
    foreach ($key in $devices.Keys) {
        if ($LiteralPath -eq "HKLM:\SYSTEM\CurrentControlSet\Enum\$key\Device Parameters" -and $Name -eq 'PortName') {
            return [pscustomobject]@{PortName=$devices[$key]}
        }
    }
}

$devices[$direct] = 'COM7'
Assert-YogaTest ((Find-YogaCdcPort) -eq 'COM7') 'direct ACM'
$present = $false
Assert-YogaTest ((Find-YogaCdcPort) -eq 'WAIT_USB') 'stale registration'
$present = $true
$devices = @{$control='COM8'}
Assert-YogaTest ((Find-YogaCdcPort) -eq 'COM8') 'composite control interface'
$parentId = $other
Assert-YogaTest ((Find-YogaCdcPort) -eq 'WAIT_PORT') 'wrong serial'
$parentId = $direct
$devices[$direct] = 'COM7'
Assert-YogaTest ((Find-YogaCdcPort) -eq 'AMBIGUOUS') 'two candidates'
$devices = @{$direct='COM7'; $other='COM7'}
Assert-YogaTest ((Find-YogaCdcPort) -eq 'AMBIGUOUS') 'reused COM number'
$devices = @{$other='COM7'}
Assert-YogaTest ((Find-YogaCdcPort) -eq 'WAIT_PORT') 'unrelated port'

$writes = [Collections.Generic.List[string]]::new()
$opens = 0
$disposed = 0
$replay = $false
$busy = $false
$roundtrip = $false
function New-YogaCdcPort([string] $Name) {
    $port = [pscustomobject]@{DtrEnable=$false; Index=0}
    Add-Member -InputObject $port -MemberType ScriptMethod -Name Open -Value { $script:opens++ }
    Add-Member -InputObject $port -MemberType ScriptMethod -Name Write -Value {
        param($Bytes,$Offset,$Length)
        $writes.Add([Text.Encoding]::ASCII.GetString($Bytes, $Offset, $Length))
        if (!$busy -and $writes.Count -eq 1) { throw [TimeoutException]::new() }
    }
    Add-Member -InputObject $port -MemberType ScriptMethod -Name Read -Value {
        param($Bytes,$Offset,$Length)
        if (!$this.DtrEnable) { throw 'DTR missing' }
        $this.Index++
        if ($roundtrip -and $this.Index -le 2) {
            $token = $writes[0].Substring(4,8)
            $ack = [Text.Encoding]::ASCII.GetBytes("$([char]30)YA1 $token $values$([char]31)")
            if ($this.Index -eq 1) { $data = [byte[]]$ack[0..46] }
            else { $data = [byte[]]$ack[47..285] }
        } elseif ($busy) {
            if ($writes.Count -lt 2) {
                # A continuous stream must not starve the second request.
                Start-Sleep -Milliseconds 20
                $data = [byte[]](0, 255)
            } else {
                # Detach without an IOException. The old handle returns zero
                # and timeouts while the same Yoga reappears on COM14.
                $devices[$direct] = 'COM14'
                if ($this.Index % 2) { return 0 }
                Start-Sleep -Milliseconds 35
                throw [TimeoutException]::new()
            }
        } elseif ($replay -and $script:opens -eq 1) {
            if ($this.Index -eq 1) { $data = [byte[]](0,255,80,82,73) }
            elseif ($this.Index -eq 2) { $data = [byte[]](86,65,84,69,10) }
            else { throw [IO.IOException]::new('disconnect') }
        } elseif ($replay -and $this.Index -eq 1) {
            $data = [byte[]](65,13,10)
        } else {
            Start-Sleep -Milliseconds 50
            throw [TimeoutException]::new()
        }
        $data.CopyTo($Bytes, $Offset)
        return $data.Length
    }
    Add-Member -InputObject $port -MemberType ScriptMethod -Name Dispose -Value {
        $script:disposed++
        if ($replay -and $script:opens -eq 1) { $devices[$direct] = 'COM14' }
    }
    return $port
}

try {
    $DurationSeconds = 1
    $lines = (Invoke-YogaCdcCapture) -join "`n"
    Assert-YogaTest ($opens -eq 0 -and $lines -match 'result=NO_OPEN') 'wrong serial never opened'
    $devices = @{$direct='COM7'}
    $lines = (Invoke-YogaCdcCapture) -join "`n"
    Assert-YogaTest ($lines -match 'result=OPEN_ZERO_BYTES sessions=1' -and !$writes.Count) 'idle, passive by default'
    $opens = $disposed = 0
    $replay = $true
    $QueryStatus = $true
    $DurationSeconds = 3
    $lines = (Invoke-YogaCdcCapture) -join "`n"
    $raw = @(Get-ChildItem -LiteralPath $temp -Filter '*.bin')
    Assert-YogaTest ($raw.Count -eq 3) 'one file per capture'
    $received = $raw | Where-Object Length -gt 0
    $bytes = [IO.File]::ReadAllBytes($received.FullName)
    Assert-YogaTest (($bytes -join ',') -eq '0,255,80,82,73,86,65,84,69,10,65,13,10') 'split reads and reconnect'
    Assert-YogaTest ($lines -notmatch 'PRIVATE' -and $lines -match 'Opened COM14 DTR=1 session=2 offset=10') 'status and offsets'
    Assert-YogaTest ($lines -match 'FIRST session=2 bytes=3' -and $lines -match 'RX session=2 delta=3 total=13') 'progress'
    Assert-YogaTest ($lines -match 'result=RECEIVED sessions=2' -and $disposed -eq 2) 'cleanup'
    Assert-YogaTest ($lines -match 'QUERY_FAILED id=[0-9a-f]{8} session=1' -and $lines -match 'QUERY id=[0-9a-f]{8} session=2') 'write timeout and retry'
    Assert-YogaTest ($writes.Count -ge 3 -and $writes.Count -le 4) 'status polling rate'
    Assert-YogaTest (@($writes | Select-Object -Unique).Count -eq $writes.Count) 'unique per request'
    foreach ($request in $writes) {
        Assert-YogaTest ($request -cmatch '\AYQ1 [0-9a-f]{8}\n\z') 'fixed query bytes'
        Assert-YogaTest ($lines.Contains("id=$($request.Substring(4,8)) ")) 'status ID matches request'
    }
    $opens = $disposed = 0
    $writes.Clear()
    $devices[$direct] = 'COM7'
    $replay = $false
    $busy = $true
    $DurationSeconds = 5
    $lines = (Invoke-YogaCdcCapture) -join "`n"
    Assert-YogaTest ($opens -eq 2 -and $disposed -eq 2) 'silent unplug'
    Assert-YogaTest ($lines -match 'Opened COM14 DTR=1 session=2 offset=[1-9]' -and $lines -match 'Closed COM14 session=2 bytes=0') 'new COM and empty reads'
    $queries = [regex]::Matches($lines, 'elapsed_ms=(\d+) QUERY id=[0-9a-f]{8} session=(\d+)')
    Assert-YogaTest ($queries.Count -eq $writes.Count -and $writes.Count -ge 4) 'read traffic and timeouts allow queries'
    Assert-YogaTest (@($writes | Select-Object -Unique).Count -eq $writes.Count) 'unique across unplug'
    $previous = @{}
    for ($i = 0; $i -lt $queries.Count; $i++) {
        $session = [int]$queries[$i].Groups[2].Value
        $ms = [int]$queries[$i].Groups[1].Value
        Assert-YogaTest (($i -lt 2) -eq ($session -eq 1)) 'no requests to a stale COM'
        if ($previous.ContainsKey($session)) {
            Assert-YogaTest (($ms - $previous[$session]) -ge 950) 'no burst after delayed reads'
        }
        $previous[$session] = $ms
    }
    $devices[$direct] = 'COM7'
    $roundtrip = $true
    $DurationSeconds = 2
    $writes.Clear()
    $lines = (Invoke-YogaCdcCapture) -join "`n"
    Assert-YogaTest ($lines.Contains("LIVE id=$($writes[0].Substring(4,8)) session=1") -and
        $lines -match 'ykb_arm=15/10/8/5/2' -and $lines -match 'replies=1') 'end-to-end reply'
    Write-Output 'PASS Yoga CDC offline PnP, passive, reconnect, bounded query, 285 frame splits, busy/idle and silent unplug'
} finally {
    if (Test-Path -LiteralPath $temp) {
        Get-ChildItem -LiteralPath $temp -File -Filter 'yoga-cdc-*' | ForEach-Object { Remove-Item -LiteralPath $_.FullName }
        Remove-Item -LiteralPath $temp
    }
}
