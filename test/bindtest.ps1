#=============================================================================
# bindtest.ps1 — drive the binding test through its phases.
#
# The test asks one question: when a third-party INF declares the same A2DP
# sink ID as the in-box driver, which one does PnP bind?
#
# Everything that can be prepared without elevation is already done:
#   bindtest.sys   built and test-signed
#   bindtest.inf   declares BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}
#   *.cer / *.pfx  signing certificate, public and private halves
#
# What remains needs administrator rights, and the middle phase needs a reboot.
#
#   Usage (in an ELEVATED PowerShell):
#     .\bindtest.ps1 -Phase prepare    # trust cert + enable test signing
#     <reboot>
#     .\bindtest.ps1 -Phase observe    # install, re-enumerate, report verdict
#     .\bindtest.ps1 -Phase cleanup    # undo everything
#
# WARNING: test signing turns off driver signature enforcement machine-wide for
# as long as it is on. Any test-signed kernel driver will load. Run cleanup when
# you are done.
#=============================================================================

param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('prepare', 'observe', 'cleanup', 'status')]
    [string]$Phase
)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath (Split-Path -Parent $MyInvocation.MyCommand.Path)

$A2DP_ID   = 'BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}'
$SERVICE   = 'BindTest'
$INF       = Join-Path (Get-Location) 'bindtest.inf'
$CER       = Join-Path (Get-Location) 'EadTest.cer'
$CERT_SUBJ = 'CN=EAD Test'

function Assert-Elevated {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $pr = New-Object Security.Principal.WindowsPrincipal($id)
    if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "This phase must run in an ELEVATED PowerShell. Right-click PowerShell -> Run as administrator."
    }
}

function Get-A2dpNode {
    Get-PnpDevice -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like 'BTHENUM*' -and $_.InstanceId -like "*$A2DP_ID*" -and $_.InstanceId -notlike '*_GENERIC*' } |
        Select-Object -First 1
}

function Show-Binding {
    param($Node)

    # Diagnostics go to the host, not the pipeline. Writing them with
    # Write-Output made them trivially suppressible by a caller's `| Out-Null`,
    # which silently swallowed the entire report.
    if (-not $Node) {
        Write-Host "  no A2DP node present - is the headset connected?"
        return
    }

    $svc  = (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_Service'      -ErrorAction SilentlyContinue).Data
    $inf  = (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue).Data
    $prov = (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_DriverProvider'-ErrorAction SilentlyContinue).Data
    $prob = (Get-PnpDeviceProperty -InstanceId $Node.InstanceId -KeyName 'DEVPKEY_Device_ProblemCode'  -ErrorAction SilentlyContinue).Data

    Write-Host "  node    : $($Node.InstanceId)"
    Write-Host "  name    : $($Node.FriendlyName)"
    Write-Host "  status  : $($Node.Status)"
    Write-Host "  Service : $svc"
    Write-Host "  InfPath : $inf"
    Write-Host "  Provider: $prov"
    Write-Host "  Problem : $prob$(if ($prob -eq 22) { '  (CM_PROB_DISABLED - the device is disabled!)' } elseif ($prob -ne 0) { '  (non-zero)' })"
    Write-Host ""

    # A disabled node satisfies no demand for any driver, so both the old and
    # the new service read as Stopped and the driver question is unanswerable.
    if ($prob -eq 22) {
        Write-Host "  >>> INCONCLUSIVE: the node is disabled, so no driver loads and the"
        Write-Host "      Service field says nothing about who won. Enable the device first:"
        Write-Host "        Enable-PnpDevice -InstanceId '$($Node.InstanceId)' -Confirm:`$false"
        Write-Host ""
        return
    }

    if ($svc -eq $SERVICE) {
        Write-Host "  >>> VERDICT: PASS - our driver won the node."
        Write-Host "      The tie-break goes to the newer DriverVer, as the ranking rules predict."
    } elseif ($svc -eq 'BthA2dp') {
        Write-Host "  >>> node is owned by the in-box BthA2dp."
        Write-Host "      This is the expected BASELINE before our driver is installed."
        Write-Host "      If this is the 'after' reading in -Phase observe, the test FAILED"
        Write-Host "      and the architecture needs rethinking before more code is written."
    } else {
        Write-Host "  >>> VERDICT: UNEXPECTED service '$svc' - inspect before concluding."
    }
}

switch ($Phase) {

'prepare' {
    Assert-Elevated

    Write-Output '=== 1. trust the signing certificate (LocalMachine stores) ==='
    foreach ($store in 'Root', 'TrustedPublisher') {
        $dest = "Cert:\LocalMachine\$store"
        Import-Certificate -FilePath $CER -CertStoreLocation $dest | Out-Null
        Write-Output "  imported into $dest"
    }

    Write-Output '=== 2. check Secure Boot ==='
    try {
        $sb = Confirm-SecureBootUEFI
        Write-Output "  SecureBoot enabled: $sb"
        if ($sb) {
            Write-Output "  !! Secure Boot blocks test signing. Disable it in firmware first,"
            Write-Output "     or this test cannot run."
        }
    } catch {
        Write-Output "  Secure Boot state unreadable: $($_.Exception.Message)"
    }

    Write-Output '=== 3. enable test signing ==='
    bcdedit.exe /set testsigning on | Out-Null
    Write-Output '  testsigning on'

    Write-Output ''
    Write-Output 'NEXT: reboot, then run:  .\bindtest.ps1 -Phase observe'
}

'observe' {
    Assert-Elevated

    # Fail fast on the two preconditions. Running pnputil with test signing off
    # produces "The third-party INF does not contain digital signature
    # information", which looks like a packaging defect but is only this
    # precondition being unmet.
    $ts = (bcdedit.exe /enum '{current}') -join "`n"
    if ($ts -notmatch 'testsigning\s+Yes') {
        Write-Host 'STOP: test signing is not enabled.'
        Write-Host '  This phase requires, in exactly this order:'
        Write-Host '    1.  .\bindtest.ps1 -Phase prepare'
        Write-Host '    2.  reboot'
        Write-Host '    3.  .\bindtest.ps1 -Phase observe'
        Write-Host ''
        Write-Host '  Fix the precondition, not the package.'
        return
    }

    $cat = Join-Path (Get-Location) 'bindtest.cat'
    if (-not (Test-Path -LiteralPath $cat)) {
        Write-Host 'STOP: bindtest.cat is missing.'
        Write-Host '  Run sign-bindtest.ps1 to generate and sign the package catalog.'
        return
    }

    Write-Output '=== 1. before: who owns the node ==='
    $node = Get-A2dpNode
    Show-Binding $node

    Write-Output '=== 2. stage and install our driver package ==='
    & pnputil.exe /add-driver $INF /install
    Write-Output "  pnputil exit: $LASTEXITCODE"

    Write-Output '=== 3. force PnP to re-select the function driver ==='
    #
    # The disable/enable pair is wrapped in try/finally on purpose. Disabling a
    # device writes a PERSISTENT flag (CONFIGFLAG_DISABLED); if the matching
    # enable then fails, the device is left disabled across reboots and the
    # user loses that device with no obvious cause. That is exactly what
    # happened the first time this ran, with an innocuous-looking
    # "could not toggle the node: general failure". Always re-enable.
    if ($node) {
        $toggled = $false
        try {
            Disable-PnpDevice -InstanceId $node.InstanceId -Confirm:$false -ErrorAction Stop
            Write-Output '  node disabled'
            $toggled = $true
        } catch {
            Write-Output "  disable failed (node left as it was): $($_.Exception.Message)"
        }

        if ($toggled) {
            Start-Sleep -Seconds 2
            try {
                Enable-PnpDevice -InstanceId $node.InstanceId -Confirm:$false -ErrorAction Stop
                Write-Output '  node re-enabled'
            } catch {
                Write-Output "  !! ENABLE FAILED: $($_.Exception.Message)"
                Write-Output '  !! The node is now DISABLED and will stay disabled across reboots.'
                Write-Output '  !! Re-enable it with:'
                Write-Output "       Enable-PnpDevice -InstanceId '$($node.InstanceId)' -Confirm:`$false"
                Write-Output '     or Device Manager > right-click the device > Enable device'
                Write-Output '     or: pnputil /enable-device "' + $node.InstanceId + '"'
            }
        }

        # Never leave without reporting an actual disabled state.
        $prob = (Get-PnpDeviceProperty -InstanceId $node.InstanceId -KeyName 'DEVPKEY_Device_ProblemCode' -ErrorAction SilentlyContinue).Data
        if ($prob -eq 22) {
            Write-Output '  !! node ProblemCode=22 (CM_PROB_DISABLED) - enable it before reading anything into the results below'
        } elseif ($prob -ne 0) {
            Write-Output "  note: node ProblemCode=$prob"
        }
    }
    Start-Sleep -Seconds 4

    Write-Output '=== 4. after: who owns the node ==='
    $node2 = Get-A2dpNode
    Show-Binding $node2

    Write-Output 'If the verdict is not PASS, check that the node was actually re-enumerated.'
    Write-Output 'A driver only takes over a node at enumeration time; an unchanged Service'
    Write-Output 'means the node was never re-enumerated, not necessarily that we lost.'
}

'cleanup' {
    Assert-Elevated

    Write-Output '=== 1. remove our driver package ==='
    & pnputil.exe /enum-drivers | Select-String -Pattern $SERVICE -Context 3,3
    Get-ChildItem 'C:\Windows\INF\oem*.inf' -ErrorAction SilentlyContinue | ForEach-Object {
        if ((Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue) -match 'EadA2dp Binding Test') {
            Write-Output "  removing $($_.Name)"
            & pnputil.exe /delete-driver $_.Name /uninstall /force
        }
    }

    Write-Output '=== 2. untrust the certificate ==='
    foreach ($store in 'Root', 'TrustedPublisher') {
        Get-ChildItem "Cert:\LocalMachine\$store" |
            Where-Object { $_.Subject -eq $CERT_SUBJ } |
            ForEach-Object {
                Remove-Item -LiteralPath $_.PSPath -Force
                Write-Output "  removed from $store"
            }
    }
    Get-ChildItem Cert:\CurrentUser\My |
        Where-Object { $_.Subject -eq $CERT_SUBJ } |
        ForEach-Object {
            Remove-Item -LiteralPath $_.PSPath -Force
            Write-Output '  removed from CurrentUser\My'
        }

    Write-Output '=== 3. turn test signing back off ==='
    bcdedit.exe /set testsigning off | Out-Null
    Write-Output '  testsigning off'

    Write-Output ''
    Write-Output 'Reboot to return the machine to its normal signing policy.'
}

'status' {
    Write-Output '=== current state ==='
    $bcd = (bcdedit.exe /enum '{current}' 2>&1) -join "`n"
    if ($bcd -match 'Access is denied') {
        Write-Output '  bcdedit: needs elevation to read'
    } else {
        $m = [regex]::Match($bcd, 'testsigning\s+(\w+)')
        if ($m.Success) { Write-Output "  testsigning: $($m.Groups[1].Value)" } else { Write-Output '  testsigning: not set' }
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
