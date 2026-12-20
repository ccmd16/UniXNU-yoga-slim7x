# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $OutputDirectory,
    [ValidateRange(1, 86400)][int] $DurationSeconds = 14400,
    [switch] $QueryStatus
)

$ErrorActionPreference = 'Stop'
$yogaCdcId = 'USB\VID_1209&PID_316D\YOGA-UNIXNU-CDC'

# Only a present PnP device can own a port. Windows retains registry entries
# after detach, including stale PortName values that may have been reassigned.
function Find-YogaCdcPort {
    $absent = 'WAIT_USB'
    try {
        $usb = Get-PnpDevice -PresentOnly -InstanceId $yogaCdcId
        if (!$usb) { return $absent }
        if ($usb.InstanceId -ne $yogaCdcId -or $usb.Status -ne 'OK') { return 'USB_NOT_READY' }
        $absent = 'WAIT_PORT'
        $ports = Get-PnpDevice -PresentOnly -Class Ports
        $owners = @{}
        $matched = @()
        foreach ($device in $ports) {
            $id = $device.InstanceId
            $key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$id\Device Parameters"
            $entry = Get-ItemProperty -LiteralPath $key -Name PortName -ErrorAction SilentlyContinue
            $name = $entry.PortName
            if ($name -notmatch '^COM[1-9][0-9]*$') { continue }
            $owners[$name]++
            if ($device.Status -ne 'OK') { continue }
            # When Windows binds a composite device, interface 0 carries
            # CDC control. The serial string belongs to its USB parent.
            if ($id -match '^USB\\VID_1209&PID_316D&MI_00\\[^\\]+$') {
                $id = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Parent).Data
            }
            if ($id -eq $yogaCdcId) { $matched += $name }
        }
        if (!$matched.Count) { return $absent }
        if ($matched.Count -ne 1 -or $owners[$matched[0]] -ne 1) { return 'AMBIGUOUS' }
        return $matched[0]
    } catch {
        if ($_.CategoryInfo.Category -eq 'ObjectNotFound') { return $absent }
        return 'PNP_ERROR'
    }
}

function New-YogaCdcPort([string] $Name) {
    $serial = [IO.Ports.SerialPort]::new($Name, 115200, [IO.Ports.Parity]::None, 8, [IO.Ports.StopBits]::One)
    $serial.ReadTimeout = 150
    $serial.WriteTimeout = 150
    $serial.ReadBufferSize = 65536
    return $serial
}

function Write-CaptureStatus([string] $Message) {
    $line = [DateTimeOffset]::Now.ToString('o') + " elapsed_ms=$($clock.ElapsedMilliseconds) " + $Message
    $status.WriteLine($line)
    Write-Output $line
}

# Parse only the fixed counter frame. Do not print console bytes or interpret
# them as commands. Each ID can acknowledge at most one request in this open.
function Read-YogaCdcReply($State, [byte[]]$Bytes, [int]$Length, [long]$Now) {
    $block = $State.Tail + [Text.Encoding]::ASCII.GetString($Bytes, 0, $Length)
    $State.Tail = ''
    $last = $block.LastIndexOf([char]30)
    if ($last -lt 0) { return }
    if ($block.Length - $last -lt 286) { $State.Tail = $block.Substring($last) }
    foreach ($frame in [regex]::Matches($block, '\x1eYA1 ([0-9a-f]{8})(?: [0-9a-f]{16}){16}\x1f')) {
        $token = $frame.Groups[1].Value
        if (!$State.Pending.ContainsKey($token)) { continue }
        $age = $Now - $State.Pending[$token]
        $State.Pending.Remove($token)
        if ($age -lt 0 -or $age -gt 5000) { continue }
        $words = $frame.Value.Substring(13,272).Trim().Split(' ')
        $v = foreach ($word in $words) { [Convert]::ToUInt64($word,16) }
        $irq = for ($i=0; $i -lt 4; $i++) { ($v[4] -shr ($i*16)) -band 65535 }
        $arm = @($v[5] -band 255) + @(($v[5] -shr 8) -band 255)
        for ($i=1; $i -lt 4; $i++) { $arm += ($v[5] -shr ($i*16)) -band 65535 }
        $State.Replies++
        $edges = if ($v[3] -eq [uint64]::MaxValue) { 'n/a' } else {
            "$($v[3] -band [uint32]::MaxValue)/$($v[3] -shr 32)"
        }
        "LIVE id=$token session=$($State.Session) rtt_ms=$age us=$($v[0]) " +
          "writer=$($v[1] -shr 8)/$($v[1] -band 255) ykb_state=$($v[2] -band 65535) " +
          "ykb_why=$(($v[2] -shr 16) -band 65535) ykb_frames=$($v[2] -shr 32) edges=$edges " +
          "ykb_irq=$($irq -join '/') ykb_arm=$($arm -join '/') hold_ms=$(($v[6] -shr 16) -band 65535) " +
          "ytp_frames=$($v[7]) mdss=$($v[8] -band 255)/$(($v[8] -shr 8) -band 255) " +
          "gate=0x$($v[9].ToString('x8')) copies=$($v[10]) changed=$($v[11]) unstable=$($v[12]) " +
          "confirmed=$($v[13]) alias=$($v[14]) unavailable=$($v[15])"
    }
}

function Invoke-YogaCdcCapture {
    $null = Get-Command Get-PnpDevice,Get-PnpDeviceProperty -ErrorAction Stop
    $directory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
    $null = [IO.Directory]::CreateDirectory($directory)
    $name = 'yoga-cdc-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
    $logPath = Join-Path $directory ($name + '.bin')
    $statePath = Join-Path $directory ($name + '.status.log')
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $buffer = New-Object byte[] 4096
    $capture = [IO.File]::Open($logPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    $status = $null
    $sessions = 0
    $sequence = [long](Get-Random -Maximum 2147483647)
    $lastState = ''
    try {
        $status = [IO.StreamWriter]::new([IO.File]::Open($statePath, 'CreateNew', 'Write', 'Read'))
        $status.AutoFlush = $true
        Write-CaptureStatus "Listening for Yoga CDC 1209:316D file=$name.bin"
        while ($clock.Elapsed.TotalSeconds -lt $DurationSeconds) {
            Start-Sleep -Milliseconds 250
            $portName = Find-YogaCdcPort
            if ($clock.Elapsed.TotalSeconds -ge $DurationSeconds) { break }
            if ($portName -notmatch '^COM[1-9][0-9]*$') {
                if ($lastState -ne $portName) { Write-CaptureStatus $portName }
                $lastState = $portName
                continue
            }
            $port = New-YogaCdcPort $portName
            try {
                try {
                    $port.Open()
                    if ((Find-YogaCdcPort) -ne $portName) {
                        Write-CaptureStatus 'IDENTITY_CHANGED'
                        continue
                    }
                    $port.DtrEnable = $true
                } catch {
                    $reason = $_.Exception.GetBaseException().GetType().Name
                    $failure = "OPEN_FAILED port=$portName reason=$reason"
                    if ($lastState -ne $failure) { Write-CaptureStatus $failure }
                    $lastState = $failure
                    continue
                }

                $sessions++
                $lastState = ''
                $offset = $reported = $capture.Length
                $reportTime = $checkTime = $clock.ElapsedMilliseconds
                $nextQuery = 0
                $live = @{Pending=@{}; Tail=''; Replies=0; Session=$sessions}
                Write-CaptureStatus "Opened $portName DTR=1 session=$sessions offset=$offset"
                while ($clock.Elapsed.TotalSeconds -lt $DurationSeconds) {
                    # Opt-in, fixed status request only. No arbitrary payloads.
                    # Schedule from the last attempt, never catch up in bursts.
                    if ($QueryStatus -and $clock.ElapsedMilliseconds -ge $nextQuery) {
                        # A removed port can go quiet without throwing. Recheck
                        # before a retry. Keep PnP scans off the busy read path.
                        if ($nextQuery -and !$count -and (Find-YogaCdcPort) -ne $portName) { break }
                        $sequence++
                        $id = $sequence.ToString('x8')
                        $query = [Text.Encoding]::ASCII.GetBytes("YQ1 $id`n")
                        $message = "QUERY id=$id session=$sessions"
                        try {
                            $sent = $clock.ElapsedMilliseconds
                            $port.Write($query, 0, $query.Length)
                            foreach ($old in @($live.Pending.Keys)) {
                                if ($sent - $live.Pending[$old] -gt 5000) { $live.Pending.Remove($old) }
                            }
                            $live.Pending[$id] = $sent
                        } catch {
                            $cause = $_.Exception.GetBaseException()
                            $message = "QUERY_FAILED id=$id session=$sessions reason=$($cause.GetType().Name)"
                            if ($cause -isnot [TimeoutException]) {
                                Write-CaptureStatus $message
                                break
                            }
                        }
                        $nextQuery = $clock.ElapsedMilliseconds + 1000
                        Write-CaptureStatus $message
                    }
                    try {
                        $count = $port.Read($buffer, 0, $buffer.Length)
                        if (!$count) { Start-Sleep -Milliseconds 10 }
                    } catch {
                        $cause = $_.Exception.GetBaseException()
                        if ($cause -isnot [TimeoutException]) {
                            Write-CaptureStatus "READ_FAILED reason=$($cause.GetType().Name)"
                            break
                        }
                        $count = 0
                    }
                    # File errors are fatal. Do not mistake them for USB disconnects.
                    if ($count -gt 0) {
                        $first = $capture.Length -eq $offset
                        $capture.Write($buffer, 0, $count)
                        $capture.Flush()
                        if ($first) { Write-CaptureStatus "FIRST session=$sessions bytes=$count" }
                        if ($QueryStatus) {
                            foreach ($reply in (Read-YogaCdcReply $live $buffer $count $clock.ElapsedMilliseconds)) {
                                Write-CaptureStatus $reply
                            }
                        }
                    }
                    $now = $clock.ElapsedMilliseconds
                    if (!$count -and !$QueryStatus -and ($now - $checkTime) -ge 2000) {
                        if ((Find-YogaCdcPort) -ne $portName) { break }
                        $checkTime = $now
                    }
                    $interval = if ($capture.Length -eq $reported) { 5000 } else { 1000 }
                    if (($now - $reportTime) -ge $interval) {
                        Write-CaptureStatus "RX session=$sessions delta=$($capture.Length - $reported) total=$($capture.Length)"
                        $reported = $capture.Length
                        $reportTime = $now
                    }
                }
                Write-CaptureStatus "Closed $portName session=$sessions bytes=$($capture.Length - $offset) total=$($capture.Length) replies=$($live.Replies)"
            } finally {
                $port.Dispose()
            }
        }
        $capture.Flush($true)
        $result = if ($capture.Length) { 'RECEIVED' } elseif ($sessions) { 'OPEN_ZERO_BYTES' } else { 'NO_OPEN' }
        Write-CaptureStatus "Saved $($capture.Length) bytes result=$result sessions=$sessions"
    } finally {
        $capture.Dispose()
        if ($status) { $status.Dispose() }
    }
}

# The offline suite dot-sources the functions and supplies synthetic PnP and serial data.
if ($MyInvocation.InvocationName -ne '.') { Invoke-YogaCdcCapture }
