$ErrorActionPreference='Stop'
$drv=(Resolve-Path stage/driver).Path
& $env:INF2CAT "/driver:$drv" /os:10_GE_ARM64 /uselocaltime
if ($LASTEXITCODE) {throw 'Inf2Cat failed'}
$cert=New-SelfSignedCertificate -Subject 'CN=DroidVM GPU Test R16.2 Direct3D (unofficial build)' -Type CodeSigningCert -KeyUsage DigitalSignature -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(5) -CertStoreLocation Cert:\CurrentUser\My
Export-Certificate -Cert $cert -FilePath stage/DroidVM-GPU-Test.cer -Force | Out-Null
$cat=Join-Path $drv 'virtio_wddm_rs.cat'
& $env:SIGNTOOL sign /fd SHA256 /sha1 $cert.Thumbprint /s My $cat
if ($LASTEXITCODE) {throw 'Catalog signing failed'}
& certutil.exe -f -addstore Root stage/DroidVM-GPU-Test.cer
if ($LASTEXITCODE) {throw 'CI temporary trust failed'}
foreach($f in Get-ChildItem $drv -File|Where-Object Extension -ne '.cat') {
    & $env:SIGNTOOL verify /pa /c $cat $f.FullName
    if ($LASTEXITCODE) {throw "Catalog member invalid: $($f.Name)"}
}
$m=Get-Content core-hashes.json -Raw | ConvertFrom-Json
foreach($e in $m.PSObject.Properties) {
    if ((Get-FileHash (Join-Path $drv $e.Name)).Hash -ne $e.Value) {throw "Binary changed: $($e.Name)"}
}
foreach($p in 'stage/Vendor.ps1','stage/install.ps1','stage/uninstall.ps1','stage/probes/Test-Unified.ps1','stage/probes/Test-Direct3D.ps1','stage/probes/Invoke-GpuProbe.ps1') {
    $tokens=$null;$errors=$null
    [void][System.Management.Automation.Language.Parser]::ParseFile((Resolve-Path $p),[ref]$tokens,[ref]$errors)
    if ($errors.Count) {throw ($errors -join '; ')}
}
$iscc=Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Inno Setup 6\ISCC.exe'
if (!(Test-Path $iscc)) {choco install innosetup -y --no-progress; if ($LASTEXITCODE) {throw 'Inno Setup failed'}}
Push-Location stage
try {& $iscc /Q /DAppVersion=16.2.0 setup.iss; if ($LASTEXITCODE) {throw 'Inno build failed'}} finally {Pop-Location}
New-Item -ItemType Directory dist | Out-Null
Copy-Item stage/DroidVM-GPU-Setup.exe dist/
Compress-Archive -Path stage/driver,stage/DroidVM-GPU-Test.cer,stage/Vendor.ps1,stage/install.ps1,stage/uninstall.ps1,stage/probes,stage/README-install.txt,stage/LICENSE.txt -DestinationPath dist/DroidVM-GPU-driver.zip
Get-ChildItem dist -File|ForEach-Object {"{0}  {1}" -f (Get-FileHash $_.FullName).Hash.ToLower(),$_.Name}|Set-Content dist/SHA256SUMS.txt
