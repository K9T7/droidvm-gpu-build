$ErrorActionPreference = 'Stop'
$drv = (Resolve-Path stage/driver).Path
$cat = Join-Path $drv 'virtio_wddm_rs.cat'
Write-Host 'Generating catalog'
& $env:INF2CAT "/driver:$drv" /os:10_GE_ARM64 /uselocaltime
if ($LASTEXITCODE) { throw 'Inf2Cat failed' }
Write-Host 'Creating ephemeral test certificate'
$cert = New-SelfSignedCertificate -Subject 'CN=DroidVM GPU Test R12.2 (unofficial build)' -Type CodeSigningCert -KeyUsage DigitalSignature -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(5) -CertStoreLocation Cert:\CurrentUser\My
Export-Certificate -Cert $cert -FilePath stage/DroidVM-GPU-Test.cer -Force | Out-Null
Write-Host 'Signing catalog'
& $env:SIGNTOOL sign /fd SHA256 /sha1 $cert.Thumbprint /s My $cat
if ($LASTEXITCODE) { throw 'Catalog signing failed' }
if ((Get-AuthenticodeSignature $cat).SignerCertificate.Thumbprint -ne $cert.Thumbprint) { throw 'Catalog signer mismatch' }
Write-Host 'Trusting temporary test certificate on disposable CI runner only'
& certutil.exe -f -addstore Root stage/DroidVM-GPU-Test.cer
if ($LASTEXITCODE) { throw 'CI trust import failed' }
foreach ($f in Get-ChildItem $drv -File | Where-Object Extension -ne '.cat') {
    Write-Host "Verify catalog member: $($f.Name)"
    & $env:SIGNTOOL verify /pa /c $cat $f.FullName
    if ($LASTEXITCODE) { throw "Catalog verification failed: $($f.Name)" }
}
