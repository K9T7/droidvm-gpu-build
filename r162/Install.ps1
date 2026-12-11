# R12 installer hotfix. Driver bytes and Windows trust policy are unchanged.
param([string]$Dir = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
. (Join-Path $Dir 'Vendor.ps1')
function Test-MachineCertificate {
    param([string]$Store,[string]$Thumbprint)
    $s = New-Object System.Security.Cryptography.X509Certificates.X509Store($Store,'LocalMachine')
    try {
        $s.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadOnly)
        return ($s.Certificates.Find('FindByThumbprint',$Thumbprint,$false).Count -gt 0)
    } finally { $s.Close() }
}
function Ensure-MachineCertificate {
    param([string]$Store,[string]$Path,[string]$Thumbprint)
    try { if (Test-MachineCertificate $Store $Thumbprint) { Write-Host "Already trusted: $Store"; return } }
    catch { Write-Warning "Cannot inspect store: $_" }
    try { Import-Certificate -FilePath $Path -CertStoreLocation "Cert:\LocalMachine\$Store" -ErrorAction Stop | Out-Null }
    catch { Write-Warning "Import-Certificate failed for $Store : $_" }
    try { if (Test-MachineCertificate $Store $Thumbprint) { Write-Host "Verified certificate: $Store"; return } }
    catch { Write-Warning "Cannot verify import: $_" }
    Write-Host "Trying certutil for $Store"
    & "$env:SystemRoot\System32\certutil.exe" -addstore $Store $Path | Write-Host
    $code = $LASTEXITCODE
    if (Test-MachineCertificate $Store $Thumbprint) { Write-Host "Verified certificate after certutil: $Store"; return }
    throw "Certificate trust failed in $Store (certutil exit $code). Check administrator rights or certificate policy."
}
function Get-ExactStagedPackage {
    param([string]$Inf,[string]$Catalog)
    $ih = (Get-FileHash -LiteralPath $Inf).Hash
    $ch = (Get-FileHash -LiteralPath $Catalog).Hash
    $published = @(Get-ChildItem "$env:SystemRoot\INF\oem*.inf" -File | Where-Object { (Get-FileHash -LiteralPath $_.FullName).Hash -eq $ih })
    if (-not $published.Count) { throw 'Exact R16.2 INF not registered as an OEM driver.' }
    $matches = @(Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository" -Directory -Filter 'virtio_wddm_rs.inf_*' | Where-Object {
        $i=Join-Path $_.FullName 'virtio_wddm_rs.inf'
        $c=Join-Path $_.FullName 'virtio_wddm_rs.cat'
        (Test-Path -LiteralPath $i -PathType Leaf) -and (Test-Path -LiteralPath $c -PathType Leaf) -and
        (Get-FileHash -LiteralPath $i).Hash -eq $ih -and (Get-FileHash -LiteralPath $c).Hash -eq $ch
    })
    if (-not $matches.Count) { throw 'Exact signed R16.2 INF/catalog not found together in Driver Store.' }
    return @($published | ForEach-Object { $_.Name })
}
$log = Join-Path $env:ProgramData 'DroidVM-GPU\install.log'
New-Item -ItemType Directory -Force (Split-Path $log) | Out-Null
Start-Transcript -Path $log -Append | Out-Null
$exitCode = 1
try {
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run setup as administrator.' }
    if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'Native ARM64 Windows PowerShell required.' }
    if(@(Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository" -Directory -Filter 'virtio_wddm_rs.inf_*').Count){throw 'Clean test VM required: prior VirtIO GPU package detected. Do not upgrade the stable VM.'}
    foreach($v in 'R151','R142','R13'){if(Test-Path (Join-Path $env:ProgramFiles "DroidVM-GPU-$v\registration.json")){throw 'Existing GPU installation; use a clean test VM only'}}
    $oldIcd='';$oldVersion=''
    foreach($v in @('R142','R13')){
        $path=Join-Path $env:ProgramFiles "DroidVM-GPU-$v\registration.json"
        if(!(Test-Path -LiteralPath $path)){continue}
        $old=Get-Content -LiteralPath $path -Raw|ConvertFrom-Json
        if($v -eq 'R142'){Assert-Record $old 'DroidVM-R142-unified' 'viogpucl.dll'}else{Assert-Record $old 'DroidVM-R13-unified' 'viogpucl_arm64.dll'}
        if(!(Get-Vendor Registry64 $old.icd)){throw 'Previous package vendor is not active'}
        $oldIcd=$old.icd;$oldVersion=$v;break
    }
    if(Test-Path (Join-Path $Dir 'registration.json')){throw 'Existing R16.2 ownership record; use uninstall before retrying'}
    foreach($view in 'Registry64','Registry32'){
        $b=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$view)
        try{
            $k=$b.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors')
            if($k){try{
                foreach($n in $k.GetValueNames()){
                    if($n -match 'viogpucl|DroidVM-OpenCL' -and !($view -eq 'Registry64' -and $oldIcd -and $n -ieq $oldIcd)){throw "Unexpected existing DroidVM vendor: $n"}
                }
            }finally{$k.Dispose()}}
        }finally{$b.Dispose()}
    }
    foreach($folder in 'System32','SysWOW64'){
        foreach($name in 'OpenCL.dll','vulkan-1.dll'){
            if(!(Test-Path -LiteralPath (Join-Path "$env:SystemRoot\$folder" $name))){Write-Warning "Existing public loader missing: $folder\$name; driver installed but corresponding public API may be unavailable. No Windows DLLs overwritten."}
        }
    }
    $cer = Join-Path $Dir 'DroidVM-GPU-Test.cer'
    $inf = Join-Path $Dir 'driver\virtio_wddm_rs.inf'
    $cat = Join-Path $Dir 'driver\virtio_wddm_rs.cat'
    foreach ($p in @($cer,$inf,$cat)) { if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Missing package file: $p" } }
    $certificate = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($cer)
    $signature = Get-AuthenticodeSignature -FilePath $cat
    if (-not $signature.SignerCertificate -or $signature.SignerCertificate.Thumbprint -ne $certificate.Thumbprint -or $signature.Status -eq 'HashMismatch') { throw 'Catalog signer mismatch or invalid catalog hash.' }
    try { Checkpoint-Computer -Description 'Before DroidVM GPU driver' -RestorePointType DEVICE_DRIVER_INSTALL } catch { Write-Host "Restore point skipped: $_" }
    Ensure-MachineCertificate 'Root' $cer $certificate.Thumbprint
    # Publisher ACL/policy is never altered. Windows may prompt or reject the package normally.
    try { Ensure-MachineCertificate 'TrustedPublisher' $cer $certificate.Thumbprint }
    catch { Write-Warning "Publisher store unavailable: $_. Continuing with normal Windows driver trust checks; approve the matching publisher if prompted." }
    $bcd = (& "$env:SystemRoot\System32\bcdedit.exe" /enum '{current}') -join [Environment]::NewLine
    if ($LASTEXITCODE -ne 0) { throw 'Cannot read boot configuration.' }
    if ($bcd -notmatch '(?im)^\s*testsigning\s+(Yes|Sim|Ja|Oui|Si)\s*$') {
        & "$env:SystemRoot\System32\bcdedit.exe" /set testsigning on | Write-Host
        if ($LASTEXITCODE -ne 0) { throw 'Cannot enable test signing; check boot policy.' }
        Set-Content (Join-Path (Split-Path $log) 'testsigning-enabled-by-us') '1'
    }
    & "$env:SystemRoot\System32\pnputil.exe" /add-driver $inf /install | Write-Host
    $pnpCode = $LASTEXITCODE
    if ($pnpCode -notin 0,3010,259) { throw "PnPUtil failed with code $pnpCode. See install.log and setupapi.dev.log." }
    $packages = @(Get-ExactStagedPackage $inf $cat)
    Write-Host "Verified exact unified Driver Store package: $($packages -join ', ')"
    $matches=@(Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository" -Directory -Filter 'virtio_wddm_rs.inf_*' | Where-Object {
        $i=Join-Path $_.FullName 'virtio_wddm_rs.inf'
        $c=Join-Path $_.FullName 'virtio_wddm_rs.cat'
        (Test-Path -LiteralPath $i) -and (Test-Path -LiteralPath $c) -and
        (Get-FileHash -LiteralPath $i).Hash -eq (Get-FileHash -LiteralPath $inf).Hash -and
        (Get-FileHash -LiteralPath $c).Hash -eq (Get-FileHash -LiteralPath $cat).Hash
    })
    if ($matches.Count -ne 1) {throw 'Expected exactly one unified staged package.'}
    $driverRoot=$matches[0].FullName
    foreach ($f in Get-ChildItem (Join-Path $Dir 'driver') -File) {
        $installed=Join-Path $driverRoot $f.Name
        if (!(Test-Path -LiteralPath $installed -PathType Leaf) -or (Get-FileHash -LiteralPath $installed).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) {throw "Staged file mismatch: $($f.Name)"}
    }
    $icd=Join-Path $driverRoot 'viogpucl.dll'
    $wow=Join-Path $driverRoot 'viogpucl_x86.dll'
    $state=Join-Path $Dir 'registration.json'
    if((Get-Vendor Registry64 $icd) -or (Get-Vendor Registry32 $wow)){throw 'Unowned new vendor entry'}
    @{owner='DroidVM-R162-experimental';oldIcd=$oldIcd;oldVersion=$oldVersion;icd=$icd;wowIcd=$wow;infHash=(Get-FileHash -LiteralPath $inf).Hash;catHash=(Get-FileHash -LiteralPath $cat).Hash;packages=@($packages);driverRoot=$driverRoot} | ConvertTo-Json | Set-Content -LiteralPath $state -Encoding UTF8
    try{
        Set-Vendor Registry64 $icd $true
        Set-Vendor Registry32 $wow $true
        if($oldIcd){Set-Vendor Registry64 $oldIcd $false}
    }catch{
        if($oldIcd){Set-Vendor Registry64 $oldIcd $true}
        Set-Vendor Registry32 $wow $false
        Set-Vendor Registry64 $icd $false
        throw
    }
    Write-Host "OPENCL64_REGISTERED=$icd"
    Write-Host "OPENCL32_REGISTERED=$wow"
    # Preserve existing shader caches for R13 rollback.
    try {
        $devices = @(Get-CimInstance Win32_PnPSignedDriver -ErrorAction Stop | Where-Object { $_.DeviceID -like 'PCI\VEN_1AF4&DEV_1050*' -and $_.InfName -in $packages })
        if ($devices.Count) { Write-Host 'R16.2 associated with VirtIO GPU; rendering still needs testing.' }
        else { Write-Host 'R16.2 staged, not yet associated with VirtIO GPU.' }
    } catch { Write-Warning "Device association unknown: $_" }
    Write-Host 'SUCCESS: R16.2 staged and both OpenCL views registered. Shut down completely before enabling VirtIO GPU.'
    $exitCode = 0
} catch { Write-Host "INSTALL FAILED: $_"; Write-Host "Diagnostic log: $log" }
finally { Stop-Transcript | Out-Null }
exit $exitCode
