#=============================================================================
# run-m1-test.ps1 — M1 runtime acceptance test for EadA2dp.sys.
#
# Asks whether the skeleton driver, once bound to the headset's A2DP device
# node, (1) wins the node, (2) starts, and (3) produces a KS audio endpoint
# the audio stack enumerates.
#
#   Usage (in an ELEVATED PowerShell):
#     .\run-m1-test.ps1 -Phase prepare    # trust cert + enable test signing
#     <reboot>
#     .\run-m1-test.ps1 -Phase observe    # install, re-enumerate, report
#     .\run-m1-test.ps1 -Phase cleanup    # undo everything, restore BthA2dp
#     .\run-m1-test.ps1 -Phase status     # read-only state
#
# Every phase writes a transcript to driver\build\m1-<phase>.log.
#
# WARNING: test signing disables driver signature enforcement machine-wide
# until -Phase cleanup + reboot.  Run cleanup when done.
#
# Expected while installed: the headset produces NO audio (the skeleton plays
# nothing by design).  That is the test, not a failure.
#=============================================================================

param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('prepare', 'observe', 'cleanup', 'status')]
    [string]$Phase
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$stage   = Join-Path $here 'build\stage'
$logPath = Join-Path $here "build\m1-$Phase.log"

$A2DP_ID   = 'BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}'
$SERVICE   = 'EadA2dp'
$INF_MARK  = 'Enhanced A2DP Driver Bluetooth Stereo'   # unique to this driver's INF
$CER       = Join-Path (Split-Path -Parent $here) 'test\EadTest.cer'
$CERT_SUBJ = 'CN=EAD Test'

Start-Transcript -Path $logPath -Force | Out-Null

function Assert-Elevated {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $pr = New-Object Security.Principal.WindowsPrincipal($id)
    if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'This phase must run in an ELEVATED PowerShell.'
    }
}

function Get-A2dpNode {
    Get-PnpDevice -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like 'BTHENUM*' -and $_.InstanceId -like "*$A2DP_ID*" -and $_.InstanceId -notlike '*_GENERIC*' } |
        Select-Object -First 1
}

function Get-NodeService { param($Node)
    (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_Service' -ErrorAction SilentlyContinue).Data
}
function Get-NodeProblem { param($Node)
    (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_ProblemCode' -ErrorAction SilentlyContinue).Data
}

function Show-Binding {
    param($Node)

    if (-not $Node) {
        Write-Host '  no A2DP node present - is the headset paired?'
        return
    }

    $svc  = Get-NodeService $Node
    $prob = Get-NodeProblem $Node

    Write-Host "  node    : $($Node.InstanceId)"
    Write-Host "  name    : $($Node.FriendlyName)"
    Write-Host "  status  : $($Node.Status)"
    Write-Host "  Service : $svc"
    Write-Host "  Problem : $prob$(if ($prob -eq 22) { '  (CM_PROB_DISABLED - the device is disabled!)' } elseif ($prob -ne 0) { '  (non-zero - driver did not start cleanly)' })"
    Write-Host ''

    if ($prob -eq 22) {
        Write-Host '  >>> INCONCLUSIVE: node disabled; enable it first:'
        Write-Host "      Enable-PnpDevice -InstanceId '$($Node.InstanceId)' -Confirm:`$false"
        return
    }

    if ($svc -eq $SERVICE) {
        # A node property is an ASSIGNMENT, not a running state.  The live
        # driver swap can fail (or pnputil can leave a reboot-pending install),
        # in which case the old driver keeps running the device while every
        # property already reads as ours - and now that our INF renamed the
        # device, even the old driver's audio endpoints show our name.  The
        # only pass is the image actually running.
        $runState = (Get-CimInstance Win32_SystemDriver -Filter "Name='$SERVICE'" -ErrorAction SilentlyContinue).State
        $ver      = (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion' -ErrorAction SilentlyContinue).Data
        Write-Host "  assigned driver : $svc ($ver)   image state: $runState"

        if ($runState -eq 'Running' -and $prob -eq 0) {
            Write-Host "  >>> VERDICT (binding): PASS - $SERVICE is loaded and owns the node."
        } elseif ($runState -eq 'Running') {
            Write-Host "  >>> VERDICT (binding): PASS but driver reports ProblemCode $prob."
        } else {
            Write-Host "  >>> VERDICT (binding): STAGED, NOT RUNNING - the node is assigned to"
            Write-Host "      $SERVICE but that image has not started (state '$runState').  Typical"
            Write-Host "      causes: pnputil left a reboot-pending install (3010), or the device"
            Write-Host "      restart failed.  Reboot and re-run observe; do not read this as a pass."
        }
    } elseif ($svc -eq 'BthA2dp') {
        Write-Host '  >>> node owned by the in-box BthA2dp (baseline / restored state).'
    } else {
        Write-Host "  >>> VERDICT: UNEXPECTED service '$svc'."
    }
}

function Show-DriverAndEndpoint {
    Write-Host '=== driver service state ==='
    $runState = 'not-present'
    $drv = Get-CimInstance Win32_SystemDriver -Filter "Name='$SERVICE'" -ErrorAction SilentlyContinue
    if ($drv) {
        $runState = $drv.State
        Write-Host "  $SERVICE : State=$($drv.State) Started=$($drv.Started) Path=$($drv.PathName)"
    } else {
        Write-Host "  $SERVICE : service not present"
    }
    $bth = Get-CimInstance Win32_SystemDriver -Filter "Name='BthA2dp'" -ErrorAction SilentlyContinue
    if ($bth) { Write-Host "  BthA2dp : State=$($bth.State) Started=$($bth.Started)" }

    Write-Host '=== audio endpoint enumeration ==='
    $found = $false
    for ($i = 0; $i -lt 3 -and -not $found; $i++) {
        Start-Sleep -Seconds 4
        $eps = Get-PnpDevice -Class AudioEndpoint -PresentOnly -ErrorAction SilentlyContinue |
               Where-Object { $_.FriendlyName -like '*Enhanced A2DP*' }
        if ($eps) {
            $found = $true
            foreach ($e in $eps) {
                Write-Host "  ENDPOINT: $($e.Status)  $($e.FriendlyName)  [$($e.InstanceId)]"
            }
        }
    }
    if (-not $found) {
        Write-Host '  no Enhanced A2DP-named audio endpoint enumerated.'
    }
    Write-Host ''
    if ($runState -ne 'Running') {
        Write-Host "  >>> VERDICT (endpoint): DEFERRED - $SERVICE is not running (state '$runState'),"
        Write-Host '      so endpoints seen here belong to the previous driver; the device name was'
        Write-Host '      renamed by our INF, which is why they carry our name.  Reboot first.'
    } elseif ($found) {
        Write-Host '  >>> VERDICT (endpoint): PASS - endpoints exist with the new driver running.'
    } else {
        Write-Host '  >>> VERDICT (endpoint): endpoint NOT present.'
    }
}

function Toggle-Node {
    param($Node)

    # Never use Disable-PnpDevice here: it sets a PERSISTENT disabled flag and
    # if the matching enable fails the device stays missing across reboots
    # (ProblemCode 22).  pnputil /restart-device re-selects/restarts the device
    # without that risk.  If the node is already disabled, just enable it.
    if ((Get-NodeProblem $Node) -eq 22) {
        Write-Output '  node is currently DISABLED; enabling it'
        for ($i = 0; $i -lt 3; $i++) {
            try {
                Enable-PnpDevice -InstanceId $Node.InstanceId -Confirm:$false -ErrorAction Stop
                Write-Output '  node enabled'
                break
            } catch {
                Write-Output "  enable attempt $($i + 1) failed: $($_.Exception.Message)"
                Start-Sleep -Seconds 2
            }
        }
        $prob = Get-NodeProblem $Node
        if ($prob -eq 22) {
            Write-Output '  !! node still ProblemCode=22 after enable attempts'
            Write-Output "  !! Re-enable:  Enable-PnpDevice -InstanceId '$($Node.InstanceId)' -Confirm:`$false"
        }
        return
    }

    $restartOut = & pnputil.exe /restart-device $Node.InstanceId 2>&1 | Out-String
    Write-Output ($restartOut.Trim())
    if ($LASTEXITCODE -eq 0) {
        Write-Output '  node restarted via pnputil /restart-device'
    } else {
        Write-Output "  pnputil /restart-device failed (exit $LASTEXITCODE); reboot to reload the driver"
        $prob = Get-NodeProblem $Node
        if ($prob -eq 22) {
            Write-Output '  !! node is disabled; enable it before reading results:'
            Write-Output "     Enable-PnpDevice -InstanceId '$($Node.InstanceId)' -Confirm:`$false"
        }
    }

    $prob = Get-NodeProblem $Node
    if ($prob -ne 0 -and $prob -ne 22) {
        Write-Output "  note: node ProblemCode=$prob"
    }
}

try {

switch ($Phase) {

'prepare' {
    Assert-Elevated

    Write-Output '=== 1. trust the signing certificate (LocalMachine stores) ==='
    if (-not (Test-Path -LiteralPath $CER)) { throw "certificate export missing: $CER (run sign-package.ps1 first)" }
    foreach ($store in 'Root', 'TrustedPublisher') {
        # certutil instead of Import-Certificate: the PKI cmdlet depends on
        # the Cert: drive, which PowerShell 7 (an app-execution-alias target
        # for "powershell" on this machine) does not provide.
        certutil.exe -addstore $store $CER | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "certutil -addstore $store failed ($LASTEXITCODE)" }
        Write-Output "  imported into $store"
    }

    Write-Output '=== 2. Secure Boot check ==='
    try {
        $sb = Confirm-SecureBootUEFI
        Write-Output "  SecureBoot enabled: $sb"
        if ($sb) { Write-Output '  !! Secure Boot blocks test signing. Disable it in firmware first.' }
    } catch {
        Write-Output "  Secure Boot state unreadable: $($_.Exception.Message)"
    }

    Write-Output '=== 3. enable test signing ==='
    bcdedit.exe /set testsigning on | Out-Null
    Write-Output '  testsigning on (takes effect after reboot)'
    Write-Output ''
    Write-Output 'NEXT: reboot, then run:  .\run-m1-test.ps1 -Phase observe'
}

'observe' {
    Assert-Elevated

    $ts = (bcdedit.exe /enum '{current}') -join "`n"
    if ($ts -notmatch 'testsigning\s+Yes') {
        Write-Host 'STOP: test signing is not enabled.  Order is: prepare -> reboot -> observe.'
        return
    }

    $inf = Join-Path $stage 'EadA2dp.inf'
    $cat = Join-Path $stage 'EadA2dp.cat'
    if (-not (Test-Path -LiteralPath $inf) -or -not (Test-Path -LiteralPath $cat)) {
        Write-Host 'STOP: signed package missing from build\stage - run sign-package.ps1.'
        return
    }

    Write-Output '=== 1. before: who owns the node ==='
    $node = Get-A2dpNode
    Show-Binding $node

    $setupLog = 'C:\Windows\INF\setupapi.dev.log'
    $logBefore = 0
    try { $logBefore = (Get-Item -LiteralPath $setupLog -ErrorAction Stop).Length } catch { $logBefore = 0 }

    Write-Output '=== 2. stage and install the driver package ==='
    & pnputil.exe /add-driver $inf /install
    $pnputilExit = $LASTEXITCODE
    Write-Output "  pnputil exit: $pnputilExit"

    # Detect a driver update that Windows could not complete live: the device
    # query-remove is vetoed while something holds the node, or pnputil returns
    # 3010.  The package is staged and the old kernel image keeps running until
    # a reboot - toggling the node now cannot swap it.
    $newLog = ''
    try {
        $logAfter = (Get-Item -LiteralPath $setupLog -ErrorAction Stop).Length
        if ($logAfter -gt $logBefore) {
            $fs = [IO.File]::Open($setupLog, 'Open', 'Read', 'ReadWrite')
            try {
                [void]$fs.Seek($logBefore, [IO.SeekOrigin]::Begin)
                $sr = New-Object IO.StreamReader($fs)
                $newLog = $sr.ReadToEnd()
                $sr.Close()
            } finally { $fs.Close() }
        }
    } catch { }

    $rebootNeeded = ($pnputilExit -eq 3010) -or
                    ($newLog -match 'Reboot needed to complete driver update') -or
                    ($newLog -match 'CR_REMOVE_VETOED')

    if ($rebootNeeded) {
        Write-Output '  NOTE: Windows could not restart the device live (query-remove vetoed'
        Write-Output '  or pnputil returned 3010): the new driver package is staged, but the'
        Write-Output '  old kernel image is still running.  REBOOT, then run observe again.'
        Write-Output '  (The device was NOT disabled; the new driver loads on reboot.)'
        return
    }

    Write-Output '=== 3. ask PnP to restart the device with the function driver ==='
    if ($node) { Toggle-Node $node }
    Start-Sleep -Seconds 5

    Write-Output '=== 4. after: who owns the node ==='
    $node2 = Get-A2dpNode
    Show-Binding $node2

    Write-Output '=== 5. driver + endpoint ==='
    Show-DriverAndEndpoint

    Write-Output 'Not PASS?  Check where StartDevice failed:'
    Write-Output '  Get-WinEvent -LogName Microsoft-Windows-Kernel-PnP/Configuration -MaxEvents 30'
    Write-Output '  Select-String -Path C:\Windows\INF\setupapi.dev.log -Pattern EadA2dp -Context 2,6 | Select-Object -Last 40'
}

'cleanup' {
    Assert-Elevated

    Write-Output '=== 1. remove the driver package ==='
    Get-ChildItem 'C:\Windows\INF\oem*.inf' -ErrorAction SilentlyContinue | ForEach-Object {
        if ((Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue) -match [regex]::Escape($INF_MARK)) {
            Write-Output "  removing $($_.Name)"
            & pnputil.exe /delete-driver $_.Name /uninstall /force
        }
    }

    Write-Output '=== 2. re-enumerate so the in-box BthA2dp re-binds ==='
    & pnputil.exe /scan-devices
    $node = Get-A2dpNode
    if ($node) { Toggle-Node $node }
    Start-Sleep -Seconds 5
    Show-Binding (Get-A2dpNode)

    Write-Output '=== 3. untrust the certificate ==='
    foreach ($store in 'Root', 'TrustedPublisher') {
        Get-ChildItem "Cert:\LocalMachine\$store" -ErrorAction SilentlyContinue |
            Where-Object { $_.Subject -eq $CERT_SUBJ } |
            ForEach-Object { Remove-Item -LiteralPath $_.PSPath -Force; Write-Output "  removed from $store" }
    }

    Write-Output '=== 4. test signing back off ==='
    bcdedit.exe /set testsigning off | Out-Null
    Write-Output '  testsigning off'
    Write-Output ''
    Write-Output 'Reboot to return the machine to its normal signing policy.'
}

'status' {
    $bcd = (bcdedit.exe /enum '{current}' 2>&1) -join "`n"
    if ($LASTEXITCODE -ne 0 -or $bcd -match '拒绝访问|Access is denied') {
        Write-Output '  testsigning: needs elevation to read'
    } else {
        $m = [regex]::Match($bcd, 'testsigning\s+(\w+)')
        Write-Output ("  testsigning: " + $(if ($m.Success) { $m.Groups[1].Value } else { 'not set' }))
    }
    foreach ($store in 'Root', 'TrustedPublisher') {
        $c = Get-ChildItem "Cert:\LocalMachine\$store" -ErrorAction SilentlyContinue |
             Where-Object { $_.Subject -eq $CERT_SUBJ }
        Write-Output ("  cert in {0,-18}: {1}" -f $store, $(if ($c) { 'present' } else { 'absent' }))
    }
    Write-Output '=== node binding ==='
    Show-Binding (Get-A2dpNode)
}

}
}
finally {
    Stop-Transcript | Out-Null
}
