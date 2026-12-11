# R14.2 repair: resumes an already staged exact package; no PnP, certificate or boot changes.
$ErrorActionPreference='Stop'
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

try {
    $p=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if(!$p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Run native ARM64 PowerShell as administrator'}
    if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64'){throw 'Native ARM64 PowerShell required'}
    $dir=Join-Path $env:ProgramFiles 'DroidVM-GPU-R142'
    $old=Get-Content -LiteralPath (Join-Path $env:ProgramFiles 'DroidVM-GPU-R13\registration.json') -Raw|ConvertFrom-Json
    $s=Get-Content -LiteralPath (Join-Path $dir 'registration.json') -Raw|ConvertFrom-Json
    $prefix=Join-Path $env:SystemRoot 'System32\DriverStore\FileRepository\virtio_wddm_rs.inf_'
    if($old.owner -ne 'DroidVM-R13-unified' -or $s.owner -ne 'DroidVM-R142-unified' -or $old.icd -ine $s.oldIcd){throw 'Unexpected ownership state'}
    foreach($r in @($old,$s)){
        if(!$r.driverRoot.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)){throw 'Invalid driver root'}
        if((Get-FileHash -LiteralPath (Join-Path $r.driverRoot 'virtio_wddm_rs.inf')).Hash -ne $r.infHash -or (Get-FileHash -LiteralPath (Join-Path $r.driverRoot 'virtio_wddm_rs.cat')).Hash -ne $r.catHash){throw 'DriverStore identity mismatch'}
        if(!(Test-Path -LiteralPath $r.icd -PathType Leaf)){throw 'Missing ICD'}
    }
    if($old.icd -ine (Join-Path $old.driverRoot 'viogpucl_arm64.dll') -or $s.icd -ine (Join-Path $s.driverRoot 'viogpucl.dll')){throw 'Unexpected ICD names'}
    if($old.driverRoot -ieq $s.driverRoot){throw 'Unexpected same driver root'}
    $inf=Join-Path $s.driverRoot 'virtio_wddm_rs.inf'
    if((Get-Content -LiteralPath $inf -Raw) -notmatch '(?im)^\s*DriverVer\s*=\s*[^,\r\n]+,\s*20\.15\.4\.0\s*$'){throw 'Wrong R14.2 INF version'}
    if(!@($s.packages).Count){throw 'Missing staged package list'}
    foreach($n in @($s.packages)){
        if($n -notmatch '^oem[0-9]+\.inf$' -or (Get-FileHash -LiteralPath (Join-Path "$env:SystemRoot\INF" $n)).Hash -ne $s.infHash){throw 'OEM package identity mismatch'}
    }
    foreach($f in Get-ChildItem -LiteralPath (Join-Path $dir 'driver') -File){
        if((Get-FileHash -LiteralPath (Join-Path $s.driverRoot $f.Name)).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash){throw "Staged file mismatch: $($f.Name)"}
    }
    Move-DroidVMOpenCLVendor -OldIcd $old.icd -NewIcd $s.icd
    Write-Host "OPENCL_REGISTERED=$($s.icd)"
    Write-Host "REPAIR_PASS: exact R14.2 package verified; only owned OpenCL vendor entries migrated."
    Write-Host 'Shut down Windows completely, then select VirtIO GPU. Runtime validation pending.'
    exit 0
} catch {Write-Host "REPAIR_FAIL: $_";exit 1}
