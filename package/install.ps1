# DroidVM GPU driver (unofficial build) - install helper, run elevated.
param([string]$Dir = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
$log = Join-Path $env:ProgramData 'DroidVM-GPU\install.log'
New-Item -ItemType Directory -Force (Split-Path $log) | Out-Null
Start-Transcript -Path $log -Append | Out-Null
try {
    try { Checkpoint-Computer -Description 'Before DroidVM GPU driver' -RestorePointType DEVICE_DRIVER_INSTALL } catch { Write-Host "Restore point skipped: $_" }

    $cer = Join-Path $Dir 'DroidVM-GPU-Test.cer'
    foreach ($store in 'Root', 'TrustedPublisher') {
        Import-Certificate -FilePath $cer -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
        Write-Host "Certificate imported into LocalMachine\$store"
    }

    # A test-signed kernel driver only loads with TESTSIGNING enabled.
    $bcd = (bcdedit /enum '{current}') -join "`n"
    if ($bcd -notmatch 'testsigning\s+Yes') {
        bcdedit /set testsigning on | Write-Host
        if ($LASTEXITCODE -ne 0) { throw 'bcdedit /set testsigning on failed (Secure Boot enabled?)' }
        Set-Content (Join-Path (Split-Path $log) 'testsigning-enabled-by-us') '1'
    }

    $inf = Join-Path $Dir 'driver\virtio_wddm_rs.inf'
    pnputil /add-driver "$inf" /install | Write-Host
    # 0 = ok, 3010 = ok, reboot required; 259 = no matching device (still staged)
    if ($LASTEXITCODE -notin 0, 3010, 259) { throw "pnputil failed with code $LASTEXITCODE" }
    # Invalidate only driver shader caches. Keep logs, registry settings and
    # previously staged driver packages intact for rollback.
    $cacheRoots = @(
        "$env:LOCALAPPDATA\dxvk",
        "$env:LOCALAPPDATA\mesa_shader_cache",
        "$env:LOCALAPPDATA\mesa_shader_cache_sf",
        "$env:SystemRoot\System32\config\systemprofile\AppData\Local\dxvk",
        "$env:SystemRoot\ServiceProfiles\LocalService\AppData\Local\dxvk",
        "$env:SystemRoot\ServiceProfiles\NetworkService\AppData\Local\dxvk"
    )
    foreach ($profile in Get-ChildItem "$env:SystemDrive\Users" -Directory -ErrorAction SilentlyContinue) {
        if ($profile.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
        foreach ($name in 'dxvk','mesa_shader_cache','mesa_shader_cache_sf') {
            $cacheRoots += Join-Path $profile.FullName "AppData\Local\$name"
        }
    }
    foreach ($cacheRoot in ($cacheRoots | Select-Object -Unique)) {
        if (Test-Path -LiteralPath $cacheRoot -PathType Container) {
            $item = Get-Item -LiteralPath $cacheRoot -Force
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
            try {
                Get-ChildItem -LiteralPath $cacheRoot -Force -ErrorAction Stop | Remove-Item -Recurse -Force -ErrorAction Stop
                Write-Host "R12 shader cache cleared: $cacheRoot"
            } catch {
                Write-Warning "R12 cache cleanup incomplete: $cacheRoot : $_"
            }
        }
    }
    Write-Host 'Done. Reboot is required.'
} finally { Stop-Transcript | Out-Null }
