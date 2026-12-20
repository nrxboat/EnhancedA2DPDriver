#=============================================================================
# recover.ps1 — collect the crash evidence and restore the machine.
#
# Run ELEVATED (minidump access + driver removal + cert/BCD changes).
#
#   1. Copy the latest minidump to _tools\crash.dmp (evidence survives here).
#   2. Analyze it with cdb: bugcheck, faulting module, call stack ->
#      _tools\crash-analysis.txt
#   3. Run run-m1-test.ps1 -Phase cleanup as a child: remove the driver
#      package, re-enable the A2DP node so the in-box BthA2dp re-binds,
#      untrust the test certificate, turn test signing off.
#
# After this: reboot to return to the normal signing policy.
#=============================================================================

$ErrorActionPreference = 'Continue'

$tools   = 'D:\Documents\EnhancedA2dpDriver\_tools'
$cdb     = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe'
$dumpSrc = Get-ChildItem 'C:\Windows\Minidump\*.dmp' -ErrorAction SilentlyContinue |
           Sort-Object LastWriteTime -Descending | Select-Object -First 1

Write-Host '=== 1. collect minidump ==='
if ($dumpSrc) {
    Copy-Item -LiteralPath $dumpSrc.FullName -Destination (Join-Path $tools 'crash.dmp') -Force
    Write-Host "  copied $($dumpSrc.Name) -> $tools\crash.dmp"
} else {
    Write-Host '  no minidump found'
}

Write-Host '=== 2. analyze with cdb ==='
if ((Test-Path -LiteralPath $cdb) -and (Test-Path -LiteralPath (Join-Path $tools 'crash.dmp'))) {
    & $cdb -z (Join-Path $tools 'crash.dmp') `
           -y "srv*$tools\symcache*https://msdl.microsoft.com/download/symbols" `
           -c '!analyze -v; kb; q' | Out-File (Join-Path $tools 'crash-analysis.txt') -Encoding utf8
    Write-Host "  analysis -> $tools\crash-analysis.txt"
} else {
    Write-Host '  cdb or dump missing; skipped'
}

Write-Host '=== 3. cleanup (remove driver package, restore BthA2dp) ==='
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run-m1-test.ps1') -Phase cleanup

Write-Host ''
Write-Host 'DONE.  Reboot to finish restoring the normal signing policy.'
