# recover-now.ps1 — EMERGENCY recovery: the verifier retest left the machine
# unable to boot.  Run this in an ELEVATED PowerShell, in Safe Mode (Safe Mode
# is fine and is the normal way in when the machine won't boot normally — the
# Bluetooth stack, and with it the crashing device load, does not run there).
#
# What it does, in order:
#   1. deactivate Driver Verifier        (stops verification of our driver)
#   2. delete the EadA2dp service   (the verifier target)
#   3. remove the EadA2dp driver package  (driver can no longer load)
#   4. turn test signing off             (belt and braces)
#   5. restore the original crash-dump configuration (triage mode)
#   6. copy the crash dump to _tools\retest.dmp  (EVIDENCE — do not skip;
#      31.9 GB, takes several minutes; skipped if D: is too small, the dump
#      then stays on C: and can be analyzed in place)
#
# Then: reboot normally.  The machine should come up on in-box BthA2dp.

$ErrorActionPreference = 'Continue'

$pr = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host 'This script must run in an ELEVATED PowerShell.' -ForegroundColor Red
    Write-Host 'Safe Mode: Win+R -> powershell -ExecutionPolicy Bypass -File <this script>,'
    Write-Host 'or Start menu -> Windows PowerShell -> right-click -> Run as administrator.'
    Read-Host 'Press Enter to close'
    exit 1
}

$MARK      = 'Enhanced A2DP Driver Bluetooth Stereo'     # unique to our INF
$DumpDest  = 'D:\Documents\EnhancedA2dpDriver\_tools\retest.dmp'
$CC        = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'

function Step($n, $t) { Write-Host ''; Write-Host "=== $n. $t ===" }

Step 1 'Deactivate Driver Verifier'
& verifier.exe /reset
& verifier.exe /querysettings 2>&1 | Select-String 'Boot Mode|Verified Drivers'

Step 2 'Delete the EadA2dp service'
& sc.exe delete EadA2dp

Step 3 'Remove the EadA2dp driver package'
$found = $false
Get-ChildItem 'C:\Windows\INF\oem*.inf' -ErrorAction SilentlyContinue | ForEach-Object {
    if ((Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue) -match [regex]::Escape($MARK)) {
        Write-Host "  deleting driver package $($_.Name)"
        & pnputil.exe /delete-driver $_.Name /uninstall /force
        $found = $true
    }
}
if (-not $found) { Write-Host '  note: no matching oem*.inf found (already removed?)' }
& pnputil.exe /scan-devices | Out-Null

Step 4 'Turn test signing off'
& bcdedit.exe /set testsigning off

Step 5 'Restore original crash-dump configuration (triage)'
Set-ItemProperty $CC -Name CrashDumpEnabled -Value 3 -ErrorAction SilentlyContinue
Remove-ItemProperty $CC -Name DedicatedDumpFile -ErrorAction SilentlyContinue
Remove-ItemProperty $CC -Name IgnorePagefileSize -ErrorAction SilentlyContinue
Write-Host '  CrashDumpEnabled=3; dedicated-file settings removed (dump file itself is kept)'

Step 6 'Copy the crash dump as evidence'
$src = $null
if (Test-Path 'C:\dedicateddump.sys') { $src = 'C:\dedicateddump.sys' }
elseif (Test-Path 'C:\Windows\MEMORY.DMP') { $src = 'C:\Windows\MEMORY.DMP' }

if ($src) {
    $gb = (Get-Item -LiteralPath $src).Length / 1GB
    $freeD = (Get-PSDrive D).Free / 1GB
    Write-Host ("  source : {0}  ({1:N1} GB)" -f $src, $gb)
    Write-Host ("  D: free: {0:N1} GB" -f $freeD)
    if ($freeD -gt ($gb + 5)) {
        Write-Host '  copying... (several minutes, no progress bar, be patient)'
        try {
            Copy-Item -LiteralPath $src -Destination $DumpDest -Force -ErrorAction Stop
            Write-Host "  copied to $DumpDest"
        } catch {
            Write-Host "  !! COPY FAILED: $($_.Exception.Message)"
            Write-Host '  !! Do NOT delete the dump - tell the assistant; it can be analyzed in place.'
        }
    } else {
        Write-Host '  D: is too small for the copy - NOT copying.'
        Write-Host '  The dump stays at its current location; tell the assistant - it can be'
        Write-Host '  analyzed in place from Safe Mode/next boot (read-only).'
    }
} else {
    Write-Host '  no kernel dump found at C:\dedicateddump.sys or C:\Windows\MEMORY.DMP'
}

Step 7 'Final state'
& verifier.exe /querysettings 2>&1 | Select-String 'Boot Mode|Verified Drivers'
& bcdedit.exe /enum '{current}' 2>&1 | Select-String 'testsigning'
Get-ChildItem 'C:\Windows\INF\oem*.inf' -ErrorAction SilentlyContinue | ForEach-Object {
    if ((Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue) -match [regex]::Escape($MARK)) {
        Write-Host "  !! package STILL PRESENT: $($_.Name)"
    }
}
Write-Host ''
Write-Host 'Done.  Reboot normally now.'
Write-Host 'Expect: machine boots; headset audio works again via in-box BthA2dp.'
Read-Host 'Press Enter to close'
