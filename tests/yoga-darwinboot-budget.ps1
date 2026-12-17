# SPDX-License-Identifier: MIT
$ErrorActionPreference = 'Stop'
$installer = Join-Path (Split-Path -Parent $PSScriptRoot) 'tools/deploy-usb-root.ps1'
$tokens = $null
$errors = $null
$tree = [System.Management.Automation.Language.Parser]::ParseFile($installer, [ref]$tokens, [ref]$errors)
if ($errors) { throw 'Installer syntax invalid.' }
$gates = @($tree.FindAll({param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $n.Name -eq 'Assert-DarwinBootBudget'}, $false))
if ($gates.Count -ne 1) { throw 'Expected exactly one boot budget validator.' }
# Import only the pure argument guard, not the installer.
. ([ScriptBlock]::Create($gates[0].Extent.Text))
$tail = ' yoga-usb-root-lba=65821952 yoga-usb-root-sectors=34113536 yoga-usb-log-lba=224076544 yoga-usb-log-id=' +
        ('a' * 32) + ' yoga-zap-lba=226684928 yoga-zap-bytes=12088'
Assert-DarwinBootBudget (('a' * (1023 - $tail.Length)) + $tail)
foreach ($length in @(1024, 1025)) {
    $refused = $false
    try { Assert-DarwinBootBudget (('a' * ($length - $tail.Length)) + $tail) }
    catch { $refused = $true }
    if (-not $refused) { throw ('Oversized DarwinBoot command line accepted: ' + $length) }
}
$refused = $false
try { Assert-DarwinBootBudget ('dv=' + [char]0x7f) } catch { $refused = $true }
if (-not $refused) { throw 'Nonprintable parameter accepted.' }
'PASS: actual installer guard accepts 1023 and refuses 1024/1025 with root/log/ZAP suffix.'
