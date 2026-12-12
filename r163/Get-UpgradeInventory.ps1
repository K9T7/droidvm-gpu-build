# Read-only inventory for R15.3 -> R16.3 upgrade validation.
$ErrorActionPreference = 'Stop'
$state = Join-Path $env:ProgramFiles 'DroidVM-GPU-R151\registration.json'
Write-Output "=== PRIOR INSTALLATION ==="
if (Test-Path -LiteralPath $state) {
    Get-Content -LiteralPath $state -Raw
} else {
    Write-Output "STATE_NOT_FOUND=$state"
}
Write-Output "=== DISPLAY ==="
Get-CimInstance Win32_PnPSignedDriver | Where-Object { $_.DeviceID -like 'PCI\VEN_1AF4&DEV_1050*' } | Select-Object InfName,DriverVersion,DeviceID | Format-List | Out-String
Write-Output "=== DRIVER STORE ==="
Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository" -Directory -Filter 'virtio_wddm_rs.inf_*' | ForEach-Object {
    $inf = Join-Path $_.FullName 'virtio_wddm_rs.inf'
    if (Test-Path -LiteralPath $inf) {
        Write-Output $_.FullName
        Select-String -LiteralPath $inf -Pattern '^\s*DriverVer\s*=' | ForEach-Object { $_.Line }
    }
}
foreach ($view in 'Registry64','Registry32') {
    Write-Output "=== OPENCL $view ==="
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$view)
    try {
        $key = $base.OpenSubKey('SOFTWARE\Khronos\OpenCL\Vendors')
        if ($key) {
            try {
                foreach ($name in $key.GetValueNames()) {
                    if ($name -match 'viogpucl|DroidVM') { Write-Output "$name = $($key.GetValue($name)) ($($key.GetValueKind($name)))" }
                }
            } finally { $key.Dispose() }
        }
    } finally { $base.Dispose() }
}
