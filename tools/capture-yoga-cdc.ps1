# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $OutputDirectory,
    [ValidateRange(1, 86400)][int] $DurationSeconds = 14400
)

$ErrorActionPreference = 'Stop'
$null = New-Item -Path $OutputDirectory -ItemType Directory -Force
$name = 'yoga-cdc-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
$logPath = Join-Path $OutputDirectory ($name + '.bin')
$statePath = Join-Path $OutputDirectory ($name + '.status.log')
$clock = [Diagnostics.Stopwatch]::StartNew()
$buffer = New-Object byte[] 4096
$capture = [IO.File]::Open($logPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
$device = 'HKLM:\SYSTEM\CurrentControlSet\Enum\USB\VID_1209&PID_316D\YOGA-UNIXNU-CDC\Device Parameters'

function Write-CaptureStatus([string] $Message) {
    $line = [DateTimeOffset]::Now.ToString('o') + ' ' + $Message
    [IO.File]::AppendAllText($statePath, $line + [Environment]::NewLine)
    Write-Output $line
}

try {
    Write-CaptureStatus 'Listening for Yoga CDC 1209:316D'
    while ($clock.Elapsed.TotalSeconds -lt $DurationSeconds) {
        $entry = Get-ItemProperty -LiteralPath $device -Name PortName -ErrorAction SilentlyContinue
        $portName = $entry.PortName
        if ($portName -notmatch '^COM\d+$' -or $portName -notin [IO.Ports.SerialPort]::GetPortNames()) {
            Start-Sleep -Milliseconds 250
            continue
        }

        $port = [IO.Ports.SerialPort]::new($portName, 115200, [IO.Ports.Parity]::None, 8, [IO.Ports.StopBits]::One)
        $port.ReadTimeout = 150
        $port.DtrEnable = $true
        $port.ReadBufferSize = 65536
        try {
            $port.Open()
            Write-CaptureStatus "Opened $portName"
            while ($clock.Elapsed.TotalSeconds -lt $DurationSeconds) {
                try {
                    $count = $port.Read($buffer, 0, $buffer.Length)
                } catch [TimeoutException] {
                    if ($portName -notin [IO.Ports.SerialPort]::GetPortNames()) { break }
                    continue
                }
                if ($count) {
                    $capture.Write($buffer, 0, $count)
                    $capture.Flush($true)
                }
            }
        } catch [UnauthorizedAccessException], [IO.IOException], [InvalidOperationException] {
            Write-CaptureStatus "$portName closed ($($_.Exception.Message))"
        } finally {
            $port.Dispose()
        }
        Start-Sleep -Milliseconds 250
    }
} finally {
    Write-CaptureStatus "Saved $($capture.Length) bytes to $logPath"
    $capture.Dispose()
}
