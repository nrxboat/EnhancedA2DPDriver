#=============================================================================
# restore-machine.ps1 — put the machine back the way it was, in one elevated run.
#
# Does exactly what `run-m1-test.ps1 -Phase cleanup` does (remove every staged
# EadA2dp package, re-enumerate so the in-box BthA2dp re-binds, untrust the
# test certificate, testsigning off) and then clears the -diag values from the
# service key if it survived the uninstall.
#
# Elevated only: launched through Start-Process -Verb RunAs.  A reboot is still
# required to restore the normal signing policy.
#=============================================================================

$ErrorActionPreference = 'Continue'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$log  = Join-Path $here 'build\cleanup.log'

Start-Transcript -Path $log -Force | Out-Null
try {
    Write-Output "=== restore started $(Get-Date -Format o) ==="
    & (Join-Path $here 'run-m1-test.ps1') -Phase cleanup

    $key = 'HKLM:\SYSTEM\CurrentControlSet\Services\EadA2dp'
    if (Test-Path -LiteralPath $key) {
        foreach ($n in 'M2TestTone', 'M2PumpOff', 'M2PlainStereo', 'M2Bitpool',
                       'M2ForceSbc', 'M2LdacEqmid', 'M2AbrForceBad',
                       'M2SbcFrames', 'M2ZeroAudio', 'M2BadCrc',
                       'M2Frames', 'M2Sent', 'M2Packet', 'M2Packet2',
                       'M2Codec', 'M2CodecHz', 'M2CodecInfo',
                       'M2LhdcSf', 'M2LhdcBd', 'M2LhdcFf', 'M2LhdcWant', 'M2LhdcForce',
                       'M2CapDump', 'M2CapAllDump',
                       'M2LdacStatus', 'M2LdacBitrate', 'M2LdacEq') {
            Remove-ItemProperty -LiteralPath $key -Name $n -ErrorAction SilentlyContinue
        }
        Write-Output 'diagnostic values cleared from the service key'
    } else {
        Write-Output 'service key already gone with the package'
    }

    Write-Output '=== remaining EadA2dp packages ==='
    $left = 0
    Get-ChildItem 'C:\Windows\INF\oem*.inf' -ErrorAction SilentlyContinue | ForEach-Object {
        if ((Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue) -match 'EadA2dp') {
            Write-Output ("  still present: " + $_.Name)
            $left++
        }
    }
    if ($left -eq 0) { Write-Output '  none' }

    # The test driver's render endpoint outlives the package as a phantom
    # device (CM_PROB_PHANTOM).  Windows would sweep it eventually; remove it
    # now so the user's device list is exactly what it was before the tests.
    Write-Output '=== 5. remove phantom audio endpoints from the test driver ==='
    $ghosts = Get-PnpDevice -Class AudioEndpoint -ErrorAction SilentlyContinue |
              Where-Object { $_.FriendlyName -match 'Enhanced A2DP|EadA2dp' -and $_.Status -eq 'Unknown' }
    if ($ghosts) {
        foreach ($g in $ghosts) {
            Write-Output ("  removing " + $g.InstanceId)
            & pnputil.exe /remove-device $g.InstanceId
        }
    } else {
        Write-Output '  none'
    }
    Write-Output '=== restore finished ==='
} finally {
    Stop-Transcript | Out-Null
}
