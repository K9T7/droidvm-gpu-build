param([ValidateSet('OpenCL','GLES2','GLES1','LoadOnly')][string]$Test='OpenCL',[switch]$Child)
$ErrorActionPreference='Stop'
$root=$PSScriptRoot
if (-not $Child) {
    if ([System.Runtime.InteropServices.RuntimeInformation]::ProcessArchitecture -ne 'Arm64') { throw 'Use native ARM64 PowerShell 7.' }
    $log=Join-Path $root ("R13-"+$Test+".txt")
    $exe=(Get-Command pwsh -ErrorAction Stop).Source
    & $exe -NoProfile -File $PSCommandPath -Test $Test -Child 2>&1 | Tee-Object -FilePath $log
    $rc=$LASTEXITCODE
    Add-Content $log "EXIT_CODE=$rc"
    Get-Content $log -Raw | Set-Clipboard
    Write-Host "Saved and copied: $log"
    exit $rc
}
try {
    $manifest=Get-Content (Join-Path $root 'manifest.json') -Raw | ConvertFrom-Json
    foreach ($entry in $manifest.files.PSObject.Properties) {
        $p=Join-Path $root $entry.Name
        if ((Get-FileHash -LiteralPath $p).Hash -ne $entry.Value) { throw "Hash mismatch: $($entry.Name)" }
    }
    $gpu=@(Get-CimInstance Win32_VideoController | Where-Object {$_.Name -like '*Adreno 830*' -and $_.DriverVersion -eq '20.15.2.0'})
    if ($gpu.Count -ne 1 -or $gpu[0].Status -ne 'OK') { throw 'Expected active R12.2 Adreno 830 (20.15.2.0) not found.' }
    $gpu[0] | Format-List Name,DriverVersion,Status | Out-Host
    Remove-Item Env:VK_DRIVER_FILES,Env:VK_ICD_FILENAMES,Env:VK_ADD_DRIVER_FILES,Env:VK_LOADER_DRIVERS_SELECT,Env:VK_LOADER_DRIVERS_DISABLE -ErrorAction SilentlyContinue
    $env:VK_LOADER_DEBUG='error,warn,driver'
    if ($Test -eq 'OpenCL') {
        # Use the installed, working R12.2 ICD. No registry edits.
        $d=@(Get-PnpDevice -PresentOnly -Class Display | Where-Object InstanceId -like 'PCI\VEN_1AF4&DEV_1050*')
        if ($d.Count -ne 1) { throw 'Expected exactly one VirtIO display adapter' }
        $key=(Get-PnpDeviceProperty -InstanceId $d[0].InstanceId -KeyName DEVPKEY_Device_Driver).Data
        $icd=(Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$key" -Name VulkanDriverName).VulkanDriverName
        if (-not (Test-Path -LiteralPath $icd -PathType Leaf)) { throw 'Active Vulkan ICD manifest missing' }
        $json=Get-Content -LiteralPath $icd -Raw | ConvertFrom-Json
        if ($json.ICD.library_path -ne '.\vulkan_freedreno.dll') { throw 'Unexpected R12.2 ICD manifest' }
        Write-Host "ACTIVE_ICD=$icd"
        $env:VK_DRIVER_FILES=$icd
        $env:VK_ICD_FILENAMES=$icd
        $cl=Join-Path $root 'opencl'
        Push-Location $cl
        try {
            & (Join-Path $cl 'windows-flat-check-arm64.exe') (Join-Path $cl 'viogpucl_arm64.dll') 'viogpucl_vk_arm64.dll'
            if ($LASTEXITCODE) { throw 'OpenCL runtime/compiler preflight failed' }
            Add-Type -Path (Join-Path $root 'OpenCLProbe.cs')
            [R13CL]::Run((Join-Path $cl 'viogpucl_arm64.dll'))
        } finally { Pop-Location }
    } else {
        $gl=Join-Path $root 'opengl'
        # Private historical Mesa sidecar; do not touch R12.2's registered Vulkan.
        $env:VK_DRIVER_FILES=Join-Path $gl 'native-turnip.json'
        $env:VK_ICD_FILENAMES=$env:VK_DRIVER_FILES
        $env:GALLIUM_DRIVER='zink'
        $env:MESA_LOADER_DRIVER_OVERRIDE='zink'
        $mode=switch ($Test) {'GLES2' {'--gles2'} 'GLES1' {'--gles1'} 'LoadOnly' {'--load-only'}}
        & (Join-Path $gl 'gles-probe-arm64.exe') $mode $gl
        if ($LASTEXITCODE) { throw "GLES probe failed: $LASTEXITCODE" }
    }
    exit 0
} catch { Write-Host "FAIL: $_"; exit 1 }
