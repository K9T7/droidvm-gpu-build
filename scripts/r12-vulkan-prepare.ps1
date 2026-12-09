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
