# R12 installer hotfix. Driver bytes and Windows trust policy are unchanged.
param([string]$Dir = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
# Native 64-bit registry view; never recreate an existing vendor key.
function Move-DroidVMOpenCLVendor {
    param([string]$OldIcd,[string]$NewIcd)
    $baseKey=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]::Registry64)
    $key=$null
    try {
        $key=$baseKey.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors',$true)
        if (!$key) {throw 'Existing OpenCL Vendors key missing; refusing to recreate it.'}
        $prior=@{}
        foreach($n in @($OldIcd,$NewIcd)){
            $present=$key.GetValueNames() -contains $n
            if($present){
                if($key.GetValueKind($n) -ne [Microsoft.Win32.RegistryValueKind]::DWord -or $key.GetValue($n) -ne 0){throw "Unexpected vendor entry: $n"}
            }
            $prior[$n]=$present
        }
        try {
            $key.SetValue($NewIcd,0,[Microsoft.Win32.RegistryValueKind]::DWord)
            $key.DeleteValue($OldIcd,$false)
            $key.Flush()
            if($key.GetValueKind($NewIcd) -ne [Microsoft.Win32.RegistryValueKind]::DWord -or $key.GetValue($NewIcd) -ne 0 -or $key.GetValueNames() -contains $OldIcd){throw 'OpenCL migration readback failed'}
        } catch {
            foreach($n in @($OldIcd,$NewIcd)){
                if($prior[$n]){$key.SetValue($n,0,[Microsoft.Win32.RegistryValueKind]::DWord)}
                else{$key.DeleteValue($n,$false)}
            }
            $key.Flush()
            throw
        }
    } finally {if($key){$key.Dispose()};$baseKey.Dispose()}
}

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
    if (-not $published.Count) { throw 'Exact R12 INF not registered as an OEM driver.' }
    $matches = @(Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository" -Directory -Filter 'virtio_wddm_rs.inf_*' | Where-Object {
        $i=Join-Path $_.FullName 'virtio_wddm_rs.inf'
        $c=Join-Path $_.FullName 'virtio_wddm_rs.cat'
        (Test-Path -LiteralPath $i -PathType Leaf) -and (Test-Path -LiteralPath $c -PathType Leaf) -and
        (Get-FileHash -LiteralPath $i).Hash -eq $ih -and (Get-FileHash -LiteralPath $c).Hash -eq $ch
    })
    if (-not $matches.Count) { throw 'Exact signed R12 INF/catalog not found together in Driver Store.' }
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
    if (!(Test-Path "$env:SystemRoot\System32\OpenCL.dll" -PathType Leaf)) { throw 'Existing Windows OpenCL loader required.' }
    $vendorKey='HKLM:\SOFTWARE\Khronos\OpenCL\Vendors'
    if (Test-Path $vendorKey) {
        $prior=@((Get-Item $vendorKey).GetValueNames() | Where-Object {$_ -match '\\DroidVM-OpenCL-R13\.1\\'})
        if ($prior.Count) {throw 'R13.1 sidecar still registered; roll it back before unified installation.'}
    }
    # Upgrade only the exact R13 registration; keep its package and ownership.
    $oldState=Join-Path $env:ProgramFiles 'DroidVM-GPU-R13\registration.json'
    if (!(Test-Path -LiteralPath $oldState)) {throw 'R13 Unified ownership record required for this experimental upgrade.'}
    $old=Get-Content -LiteralPath $oldState -Raw | ConvertFrom-Json
    $prefix=Join-Path $env:SystemRoot 'System32\DriverStore\FileRepository\virtio_wddm_rs.inf_'
    if ($old.owner -ne 'DroidVM-R13-unified' -or !$old.driverRoot.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or $old.icd -ine (Join-Path $old.driverRoot 'viogpucl_arm64.dll')) {throw 'Unexpected R13 state.'}
    $oldInf=Join-Path $old.driverRoot 'virtio_wddm_rs.inf'
    $oldCat=Join-Path $old.driverRoot 'virtio_wddm_rs.cat'
    if ((Get-FileHash -LiteralPath $oldInf).Hash -ne $old.infHash -or (Get-FileHash -LiteralPath $oldCat).Hash -ne $old.catHash) {throw 'R13 identity mismatch'}
    $k=Get-Item -LiteralPath $vendorKey
    if ($k.GetValueKind($old.icd).ToString() -ne 'DWord' -or $k.GetValue($old.icd) -ne 0) {throw 'R13 vendor entry not active'}
    if (Test-Path (Join-Path $Dir 'registration.json')) {throw 'R14.2 already has an ownership record.'}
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
    $state=Join-Path $Dir 'registration.json'
    if (Test-Path -LiteralPath $state) {throw 'Existing unified ownership record; uninstall first.'}
    if ((Test-Path $vendorKey) -and ((Get-Item $vendorKey).GetValueNames() -contains $icd)) {throw 'Unowned OpenCL vendor entry exists.'}
    @{owner='DroidVM-R142-unified';oldIcd=$old.icd;icd=$icd;infHash=(Get-FileHash -LiteralPath $inf).Hash;catHash=(Get-FileHash -LiteralPath $cat).Hash;packages=@($packages);driverRoot=$driverRoot} | ConvertTo-Json | Set-Content -LiteralPath $state -Encoding UTF8
    Move-DroidVMOpenCLVendor -OldIcd $old.icd -NewIcd $icd
    Write-Host "OPENCL_REGISTERED=$icd"
    Write-Host 'Hybrid OpenGL/Vulkan registered by INF when device binds; device acceptance pending.'
    # Preserve existing shader caches for R13 rollback.
    try {
        $devices = @(Get-CimInstance Win32_PnPSignedDriver -ErrorAction Stop | Where-Object { $_.DeviceID -like 'PCI\VEN_1AF4&DEV_1050*' -and $_.InfName -in $packages })
        if ($devices.Count) { Write-Host 'R12 associated with VirtIO GPU; rendering still needs testing.' }
        else { Write-Host 'R12 staged, not yet associated with VirtIO GPU.' }
    } catch { Write-Warning "Device association unknown: $_" }
    Write-Host 'SUCCESS: R14.2 staged and hybrid OpenCL registered. Shut down completely before enabling VirtIO GPU.'
    $exitCode = 0
} catch { Write-Host "INSTALL FAILED: $_"; Write-Host "Diagnostic log: $log" }
finally { Stop-Transcript | Out-Null }
exit $exitCode
