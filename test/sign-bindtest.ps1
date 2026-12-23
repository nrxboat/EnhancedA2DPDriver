$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath (Split-Path -Parent $MyInvocation.MyCommand.Path)

$subject   = 'CN=EAD Test'
$signtool  = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe'
$sys       = Join-Path (Get-Location) 'bindtest.sys'
$cerPath   = Join-Path (Get-Location) 'EadTest.cer'

if (-not (Test-Path -LiteralPath $signtool)) { throw "signtool not found: $signtool" }
if (-not (Test-Path -LiteralPath $sys))      { throw "bindtest.sys not built yet" }

# 1. Self-signed code-signing certificate in the CURRENT USER store.
#    Creating it and signing do not need elevation; trusting it does.
$cert = Get-ChildItem Cert:\CurrentUser\My |
        Where-Object { $_.Subject -eq $subject } |
        Select-Object -First 1

if ($null -eq $cert) {
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $subject `
        -CertStoreLocation Cert:\CurrentUser\My `
        -KeyUsage DigitalSignature `
        -KeyAlgorithm RSA -KeyLength 2048 `
        -NotAfter (Get-Date).AddYears(3)
    Write-Output "created certificate : $($cert.Thumbprint)"
} else {
    Write-Output "reusing certificate : $($cert.Thumbprint)"
}

# 2. Export the public part; the elevated install step imports it.
Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null
Write-Output "exported public cert: $cerPath"

# 3. Sign the driver image.
#
#    Signing by store name (/n) proved unreliable here: signtool reported
#    "No certificates were found" for a certificate that plainly exists in
#    CurrentUser\My. Signing from an exported PFX sidesteps store and
#    key-container resolution entirely, and makes the test reproducible.
$pfxPath = Join-Path (Get-Location) 'EadTest.pfx'
# Per-run random PFX password unless explicitly overridden via the environment.
if (-not [string]::IsNullOrEmpty($env:EAD_TEST_PFX_PASS)) {
    $pfxPass = $env:EAD_TEST_PFX_PASS
} else {
    $bytes = New-Object byte[] 18
    [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    $pfxPass = ([Convert]::ToBase64String($bytes) -replace '[+/=]', 'x')
}
$secure  = ConvertTo-SecureString -String $pfxPass -Force -AsPlainText
Export-PfxCertificate -Cert $cert -FilePath $pfxPath -Password $secure -Force | Out-Null
Write-Output "exported pfx      : $pfxPath"

# 3. Generate the package catalog.
#
#    REQUIRED, not optional. pnputil rejects a driver package whose INF has no
#    signed catalog with "The third-party INF does not contain digital signature
#    information" — a test-signed .sys alone is not sufficient, because the .sys
#    signature and the package catalog signature are separate checks.
#
#    Inf2Cat.exe ships in bin\<ver>\x86, NOT x64. Looking only in x64 is why
#    this step was missed the first time.
$inf2cat = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x86\Inf2Cat.exe'
$here    = (Get-Location).Path
Write-Output '--- Inf2Cat ---'
& $inf2cat "/driver:$here" /os:10_X64,10_NI_X64
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed: $LASTEXITCODE" }

$cat = Join-Path (Get-Location) 'bindtest.cat'
if (-not (Test-Path -LiteralPath $cat)) { throw 'Inf2Cat reported success but produced no catalog' }

# 4. Sign the driver image and the catalog.
Write-Output '--- signtool sign ---'
foreach ($f in @($sys, $cat)) {
    & $signtool sign /v /fd SHA256 /f $pfxPath /p $pfxPass $f
    if ($LASTEXITCODE -ne 0) { throw "signtool sign failed for $f : $LASTEXITCODE" }
}

# 4. Report the resulting signature state. On a machine that has not yet
#    trusted the certificate this is expected to read NotTrusted — that is the
#    state the elevated step fixes, not a signing failure.
Write-Output '--- signature status ---'
$sig = Get-AuthenticodeSignature -LiteralPath $sys
Write-Output ("Status        : {0}" -f $sig.Status)
Write-Output ("Signer        : {0}" -f $sig.SignerCertificate.Subject)
Write-Output ("Thumbprint    : {0}" -f $sig.SignerCertificate.Thumbprint)
