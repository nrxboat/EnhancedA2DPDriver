#=============================================================================
# instrument.ps1 — crash instrumentation for the instrumented M1 retest.
#
# ELEVATED.  Phases, in order:
#
#   arm       trust the test cert, enable test signing, and switch the crash
#             dump from a triage dump to a KERNEL dump (CrashDumpEnabled=2,
#             written to C:\Windows\MEMORY.DMP).  The previous triage dump's
#             zeroed stack is exactly what made the last crash unfalsifiable.
#   <reboot>
#   verifier  stage+install the signed package (expect 3010 = pending reboot -
#             nothing loads in this session), then enable Driver Verifier
#             standard flags (+ special pool) for EadA2dp.  Verifier only
#             activates at the NEXT boot, which is also when the pending
#             install completes - so the driver's first load runs fully
#             instrumented.  Do NOT toggle the device in this session.
#   <reboot>
#   observe   run-m1-test.ps1 -Phase observe
#   disarm    verifier /reset + restore the original CrashDumpEnabled value
#             (part of recovery; needs a reboot to fully deactivate verifier).
#   status    read-only summary.
#=============================================================================

param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('arm', 'verifier', 'disarm', 'status')]
    [string]$Phase
)

$ErrorActionPreference = 'Continue'

$here     = Split-Path -Parent $MyInvocation.MyCommand.Path
$root     = Split-Path -Parent $here
$stage    = Join-Path $here 'build\stage'
$origFile = Join-Path $here 'build\crashcontrol-orig.txt'
$CER      = Join-Path $root 'test\EadTest.cer'
$CERT_SUBJ = 'CN=EAD Test'
$cc       = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'

Start-Transcript -Path (Join-Path $here "build\instrument-$Phase.log") -Force | Out-Null

function Assert-Elevated {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $pr = New-Object Security.Principal.WindowsPrincipal($id)
    if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'This phase must run in an ELEVATED PowerShell.'
    }
}

try {

switch ($Phase) {

'arm' {
    Assert-Elevated

    Write-Host '=== 1. trust the signing certificate ==='
    if (-not (Test-Path -LiteralPath $CER)) { throw "cert missing: $CER (run sign-package.ps1)" }
    foreach ($store in 'Root', 'TrustedPublisher') {
        # certutil instead of Import-Certificate (Cert: drive unavailable
        # under this machine's app-alias PowerShell 7).
        certutil.exe -addstore $store $CER | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "certutil -addstore $store failed ($LASTEXITCODE)" }
        Write-Host "  imported into $store"
    }

    Write-Host '=== 2. test signing on ==='
    bcdedit.exe /set testsigning on | Out-Null
    Write-Host '  testsigning on (effective after reboot)'

    Write-Host '=== 3. crash dump -> kernel dump ==='
    $old = (Get-ItemProperty -Path $cc -Name CrashDumpEnabled -ErrorAction SilentlyContinue).CrashDumpEnabled
    if ($null -ne $old) {
        Set-Content -LiteralPath $origFile -Value $old -Encoding ascii
        Write-Host "  original CrashDumpEnabled=$old saved to crashcontrol-orig.txt"
    }
    Set-ItemProperty -Path $cc -Name CrashDumpEnabled -Value 2 -Type DWord
    Write-Host '  CrashDumpEnabled=2 (kernel dump -> C:\Windows\MEMORY.DMP)'

    Write-Host '=== 4. environment report ==='
    $cs = Get-CimInstance Win32_ComputerSystem
    $pf = Get-CimInstance Win32_PageFileUsage -ErrorAction SilentlyContinue
    Write-Host ("  AutomaticManagedPagefile = {0}" -f $cs.AutomaticManagedPagefile)
    Write-Host ("  pagefile: {0} allocated {1} MB" -f (($pf.Name) -join ','), (($pf.AllocatedBaseSize) -join ','))
    try { Write-Host ("  SecureBoot = {0}" -f (Confirm-SecureBootUEFI)) } catch { Write-Host '  SecureBoot unreadable' }

    Write-Host ''
    Write-Host 'NEXT: reboot, then run:  .\instrument.ps1 -Phase verifier'
}

'verifier' {
    Assert-Elevated

    $ts = (bcdedit.exe /enum '{current}') -join "`n"
    if ($ts -notmatch 'testsigning\s+Yes') {
        Write-Host 'STOP: test signing is not active.  Order: arm -> reboot -> verifier.'
        return
    }

    # Crash #2 (06:44) proved that `pnputil /add-driver ... /install` restarts
    # the device IN THIS SESSION - the driver loaded and bugchecked 15 ms into
    # the restart, before this script could enable verifier.  So this phase
    # touches NOTHING: it only stages (no /install), creates the demand-start
    # service purely so verifier can target the driver, and arms verifier.
    # The load is triggered deliberately in the NEXT session, under verifier.

    Write-Host '=== 0. crash dump: try harder (complete dump via dedicated file) ==='
    Set-ItemProperty -Path $cc -Name CrashDumpEnabled -Value 1 -Type DWord      # complete
    Set-ItemProperty -Path $cc -Name IgnorePagefileSize -Value 1 -Type DWord
    Set-ItemProperty -Path $cc -Name DedicatedDumpFile -Value 'C:\dedicateddump.sys' -Type String
    Get-ItemProperty -Path $cc | Select-Object CrashDumpEnabled, IgnorePagefileSize, DedicatedDumpFile, DumpFile | Format-List | Out-String | Write-Host

    $inf = Join-Path $stage 'EadA2dp.inf'
    $cat = Join-Path $stage 'EadA2dp.cat'
    if (-not (Test-Path -LiteralPath $inf) -or -not (Test-Path -LiteralPath $cat)) {
        Write-Host 'STOP: signed package missing from build\stage - run sign-package.ps1.'
        return
    }

    Write-Host '=== 1. stage the package ONLY (no /install: nothing restarts) ==='
    & pnputil.exe /add-driver $inf
    Write-Host "  pnputil rc = $LASTEXITCODE"

    Write-Host '=== 2. create the demand-start service (verifier target; nothing loads) ==='
    $repo = Get-ChildItem 'C:\Windows\System32\DriverStore\FileRepository' -Directory |
            Where-Object { $_.Name -like 'EadA2dp.inf_*' } | Select-Object -First 1
    if (-not $repo) { Write-Host 'STOP: staged EadA2dp package not found in DriverStore.'; return }
    $stagedSys = Join-Path $repo.FullName 'EadA2dp.sys'
    Write-Host "  staged image: $stagedSys"
    if (-not (Test-Path -LiteralPath $stagedSys)) { Write-Host 'STOP: staged EadA2dp.sys missing.'; return }
    & sc.exe create EadA2dp type= kernel start= demand binPath= "\SystemRoot\System32\DriverStore\FileRepository\$($repo.Name)\EadA2dp.sys" DisplayName= "Enhanced A2DP Driver Bluetooth Stereo Service"
    Write-Host "  sc create rc = $LASTEXITCODE (1073 = already exists, fine)"
    & sc.exe qc EadA2dp | Select-String -Pattern 'SERVICE_NAME|TYPE|START_TYPE|BINARY_PATH' | ForEach-Object { Write-Host "  $_" }

    Write-Host '=== 3. enable Driver Verifier (standard flags: special pool + pool tracking + IRQL) ==='
    & verifier.exe /standard /driver EadA2dp.sys
    Write-Host "  verifier rc = $LASTEXITCODE"
    & verifier.exe /querysettings

    Write-Host ''
    Write-Host 'NOTHING was loaded and no device was touched in this session.'
    Write-Host 'NEXT: reboot (verifier becomes active), then run:'
    Write-Host '  .\run-m1-test.ps1 -Phase observe    <- this install/restart triggers'
    Write-Host '  the driver load under verifier; a fault now names the culprit.'
}

'disarm' {
    Assert-Elevated

    Write-Host '=== 1. verifier /reset ==='
    & verifier.exe /reset
    Write-Host "  rc = $LASTEXITCODE"

    Write-Host '=== 2. remove the manual demand-start service (verifier target only) ==='
    & sc.exe delete EadA2dp
    Write-Host "  sc delete rc = $LASTEXITCODE (1060 = already absent, fine)"

    Write-Host '=== 3. restore crash-dump settings ==='
    if (Test-Path -LiteralPath $origFile) {
        $old = [int]((Get-Content -LiteralPath $origFile -Raw).Trim())
        Set-ItemProperty -Path $cc -Name CrashDumpEnabled -Value $old -Type DWord
        Write-Host "  CrashDumpEnabled restored to $old"
    } else {
        Write-Host '  no saved original; leaving CrashDumpEnabled as-is'
    }
    Remove-ItemProperty -Path $cc -Name DedicatedDumpFile -ErrorAction SilentlyContinue
    Remove-ItemProperty -Path $cc -Name IgnorePagefileSize -ErrorAction SilentlyContinue
    Write-Host '  DedicatedDumpFile / IgnorePagefileSize removed (defaults restored)'

    & verifier.exe /querysettings
    Write-Host ''
    Write-Host 'Reboot to fully deactivate verifier.'
    Write-Host 'Left behind on purpose: the dump file (C:\dedicateddump.sys or C:\Windows\MEMORY.DMP) - keep it as crash evidence until the analysis is closed.'
}

'status' {
    $bcd = (bcdedit.exe /enum '{current}' 2>&1) -join "`n"
    if ($LASTEXITCODE -ne 0 -or $bcd -match '拒绝访问|Access is denied') {
        Write-Host '  testsigning: needs elevation to read'
    } else {
        $m = [regex]::Match($bcd, 'testsigning\s+(\w+)')
        Write-Host ("  testsigning: " + $(if ($m.Success) { $m.Groups[1].Value } else { 'not set' }))
    }
    $d0 = (Get-ItemProperty -Path $cc -Name CrashDumpEnabled -ErrorAction SilentlyContinue).CrashDumpEnabled
    Write-Host "  CrashDumpEnabled = $d0  (2 = kernel dump, 7 = automatic, 3 = triage)"
    if (Test-Path -LiteralPath $origFile) { Write-Host ("  saved original: " + (Get-Content -LiteralPath $origFile -Raw).Trim()) }
    Write-Host '  --- verifier settings ---'
    & verifier.exe /querysettings
}

}
}
finally {
    Stop-Transcript | Out-Null
}
