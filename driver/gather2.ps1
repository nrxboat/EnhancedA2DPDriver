#=============================================================================
# gather2.ps1 — READ-ONLY evidence collection after crash #2 (2026-10-16 06:44).
# ELEVATED (minidump + bcdedit + verifier reads).
#
# Copies the new minidump out, records the environment that decides what the
# crash means: was there a reboot between `arm` and `verifier` (boot times),
# is test signing actually active at RUNTIME, what is CrashDumpEnabled now,
# is the driver package staged / the service present, and verifier settings.
# Makes no changes.
#=============================================================================

$ErrorActionPreference = 'Continue'
$tools = 'D:\Documents\EnhancedA2dpDriver\_tools'
$here  = Split-Path -Parent $MyInvocation.MyCommand.Path

Start-Transcript -Path (Join-Path $here 'build\gather2.log') -Force | Out-Null
try {

Write-Host '=== 1. copy the newest minidump ==='
$dmp = Get-ChildItem 'C:\Windows\Minidump\*.dmp' | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($dmp) {
    Copy-Item -LiteralPath $dmp.FullName -Destination (Join-Path $tools 'crash2.dmp') -Force
    Write-Host "  copied $($dmp.Name) ($($dmp.Length) bytes, $($dmp.LastWriteTime))"
} else { Write-Host '  no minidump found' }

Write-Host '=== 2. boot history ==='
$os = Get-CimInstance Win32_OperatingSystem
Write-Host "  LastBootUpTime (now): $($os.LastBootUpTime)"
Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Kernel-General'; Id=12,13; StartTime=[datetime]'2026-10-16 06:30:00'; EndTime=[datetime]'2026-10-16 07:10:00'} -ErrorAction SilentlyContinue |
    Sort-Object TimeCreated | ForEach-Object { Write-Host ("  [{0}] {1} {2}" -f $_.Id, $_.TimeCreated.ToString('HH:mm:ss'), ($_.Message -replace '\r?\n',' ')) }

Write-Host '=== 3. crash dump configuration NOW ==='
$cc = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
Get-ItemProperty -Path $cc | Select-Object CrashDumpEnabled, DumpFile, MinidumpDir, AutoReboot | Format-List | Out-String | Write-Host

Write-Host '=== 4. test signing (BCD + watermark state) ==='
$bcd = (bcdedit.exe /enum '{current}') -join "`n"
$m = [regex]::Match($bcd, 'testsigning\s+(\w+)')
Write-Host ("  testsigning (BCD) = " + $(if ($m.Success) { $m.Groups[1].Value } else { 'not set' }))

Write-Host '=== 5. driver package / service state ==='
& sc.exe query EadA2dp
Write-Host "  sc rc = $LASTEXITCODE"
& pnputil.exe /enum-drivers | Select-String -Pattern 'EadA2dp|Enhanced A2DP' -Context 0,6 | Out-String | Write-Host

Write-Host '=== 6. verifier settings ==='
& verifier.exe /querysettings

Write-Host '=== 7. node state ==='
$n = Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like '*0000110b*' -and $_.InstanceId -notlike '*_GENERIC*' } | Select-Object -First 1
if ($n) {
    $svc  = (Get-PnpDeviceProperty -InstanceId $n.InstanceId -KeyName 'DEVPKEY_Device_Service').Data
    $prob = (Get-PnpDeviceProperty -InstanceId $n.InstanceId -KeyName 'DEVPKEY_Device_ProblemCode').Data
    Write-Host "  svc=$svc prob=$prob"
} else { Write-Host '  (no node)' }

Write-Host ''
Write-Host 'gather2 DONE (read-only).'
}
finally {
    Stop-Transcript | Out-Null
}
