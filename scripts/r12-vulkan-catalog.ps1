$ErrorActionPreference = 'Stop'
$drv = (Resolve-Path stage/driver).Path
$manifest = Join-Path $drv 'freedreno_icd.aarch64.json'
$old = Get-Content $manifest -Raw | ConvertFrom-Json
if ($old.ICD.library_path -ne 'vulkan_freedreno.dll') { throw 'Unexpected original manifest' }
Copy-Item package/freedreno_icd.aarch64.json $manifest -Force
$new = Get-Content $manifest -Raw | ConvertFrom-Json
if ($new.ICD.library_path -cne '.\vulkan_freedreno.dll' -or $new.ICD.api_version -ne $old.ICD.api_version) { throw 'Incorrect new manifest' }
$inf = Join-Path $drv 'virtio_wddm_rs.inf'
$s = Get-Content $inf -Raw
$rx = [regex]'(?im)^DriverVer\s*=\s*([^\r\n,]+),\s*20\.15\.1\.9[ \t]*\r?$'
if ($rx.Matches($s).Count -ne 1) { throw 'Unexpected original driver version' }
$date = (Get-Date).ToString('MM/dd/yyyy',[Globalization.CultureInfo]::InvariantCulture)
$s = $rx.Replace($s, "DriverVer=$date,20.15.2.0",1)
[IO.File]::WriteAllText($inf,$s,[Text.Encoding]::ASCII)
Remove-Item (Join-Path $drv 'virtio_wddm_rs.cat')
$ver = ((Get-Content versions.env | Where-Object { $_ -match '^NUGET_VER=' }) -split '=',2)[1].Trim()
Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.x64/$ver/microsoft.windows.wdk.x64.$ver.nupkg" -OutFile wdk.zip
Expand-Archive wdk.zip wdk-nuget
$inf2cat = Get-ChildItem wdk-nuget -Recurse -Filter Inf2Cat.exe | Select-Object -First 1
$signtool = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin' -Recurse -Filter signtool.exe | Where-Object FullName -match '\\x64\\' | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $inf2cat -or -not $signtool) { throw 'Missing signing tools' }
$cert = New-SelfSignedCertificate -Subject 'CN=DroidVM GPU Test R12.2 (unofficial build)' -Type CodeSigningCert -KeyUsage DigitalSignature -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(5) -CertStoreLocation Cert:\CurrentUser\My
Export-Certificate -Cert $cert -FilePath stage/DroidVM-GPU-Test.cer -Force | Out-Null
& $inf2cat.FullName "/driver:$drv" /os:10_GE_ARM64 /uselocaltime
if ($LASTEXITCODE) { throw 'Inf2Cat failed' }
$cat = Join-Path $drv 'virtio_wddm_rs.cat'
& $signtool.FullName sign /fd SHA256 /sha1 $cert.Thumbprint /s My $cat
if ($LASTEXITCODE) { throw 'Catalog signing failed' }
if ((Get-AuthenticodeSignature $cat).SignerCertificate.Thumbprint -ne $cert.Thumbprint) { throw 'Catalog signer mismatch' }
Import-Certificate -FilePath stage/DroidVM-GPU-Test.cer -CertStoreLocation Cert:\CurrentUser\Root | Out-Null
foreach ($f in @($manifest,$inf) + @(Get-ChildItem $drv -File | Where-Object Extension -in '.sys','.dll' | ForEach-Object FullName)) {
    & $signtool.FullName verify /pa /c $cat $f
    if ($LASTEXITCODE) { throw "Catalog verification failed: $f" }
}
