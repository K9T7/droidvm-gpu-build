param([ValidateSet('OpenCL','OpenGL','GLES1','GLES2')][string]$Test='OpenCL',[switch]$Child)
$ErrorActionPreference='Stop'
if ([Runtime.InteropServices.RuntimeInformation]::ProcessArchitecture -ne 'Arm64') {throw 'Use native ARM64 PowerShell 7.'}
if (!$Child) {
    $log=Join-Path $env:TEMP ("DroidVM-R13-"+$Test+".txt")
    & (Get-Command pwsh).Source -NoProfile -File $PSCommandPath -Test $Test -Child 2>&1 | Tee-Object -FilePath $log
    $rc=$LASTEXITCODE
    Add-Content -LiteralPath $log "EXIT_CODE=$rc"
    try {Get-Content -LiteralPath $log -Raw | Set-Clipboard} catch {}
    Write-Host "LOG=$log"
    exit $rc
}
try {
    $gpu=@(Get-CimInstance Win32_VideoController | Where-Object {$_.Name -like '*Adreno 830*' -and $_.DriverVersion -eq '20.15.3.0' -and $_.Status -eq 'OK'})
    if ($gpu.Count -ne 1) {throw 'Expected active R13 version 20.15.3.0.'}
    $dev=@(Get-PnpDevice -PresentOnly -Class Display | Where-Object InstanceId -like 'PCI\VEN_1AF4&DEV_1050*')
    if ($dev.Count -ne 1) {throw 'Expected one VirtIO display adapter'}
    $key=(Get-PnpDeviceProperty -InstanceId $dev[0].InstanceId -KeyName DEVPKEY_Device_Driver).Data
    $reg=Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$key"
    $icd=$reg.VulkanDriverName
    $root=Split-Path $icd
    if (!(Test-Path "$root\freedreno_icd.aarch64.json") -or (Get-Content $icd -Raw | ConvertFrom-Json).ICD.library_path -ne '.\vulkan_freedreno.dll') {throw 'Expected unchanged Vulkan manifest.'}
    $gl=@($reg.OpenGLDriverName)
    if ($gl.Count -ne 1 -or $gl[0] -ine (Join-Path $root 'viogpuopengl_arm64.dll')) {throw 'Native OpenGL device registration mismatch.'}
    Remove-Item Env:OCL_ICD_FILENAMES,Env:OCL_ICD_VENDORS,Env:VK_DRIVER_FILES,Env:VK_ICD_FILENAMES,Env:VK_ADD_DRIVER_FILES,Env:VK_LOADER_DRIVERS_SELECT,Env:VK_LOADER_DRIVERS_DISABLE,Env:GALLIUM_DRIVER,Env:MESA_LOADER_DRIVER_OVERRIDE -ErrorAction SilentlyContinue
    $env:VK_LOADER_DEBUG='error,warn,driver'
    Write-Host "ACTIVE_DRIVERSTORE=$root"
    if ($Test -eq 'OpenCL') {
        $vendor=Join-Path $root 'viogpucl_arm64.dll'
        $k=Get-Item 'HKLM:\SOFTWARE\Khronos\OpenCL\Vendors'
        if ($k.GetValueKind($vendor).ToString() -ne 'DWord' -or $k.GetValue($vendor) -ne 0) {throw 'OpenCL not registered.'}
        Add-Type -Path (Join-Path $PSScriptRoot 'OpenCLProbe.cs')
        [R13CL]::Run("$env:SystemRoot\System32\OpenCL.dll")
        $loaded=@([Diagnostics.Process]::GetCurrentProcess().Modules|Where-Object {$_.FileName -ieq $vendor})
        if ($loaded.Count -ne 1) {throw 'Expected exact staged clvk module not observed.'}
        Write-Host 'SYSTEM_OPENCL_REGISTERED_PASS'
    } elseif ($Test -eq 'OpenGL') {
        & (Join-Path $PSScriptRoot 'system-probe-arm64.exe') --system $root
        if ($LASTEXITCODE) {throw "WGL system probe failed: $LASTEXITCODE"}
        Write-Host 'SYSTEM_OPENGL_WGL_PASS'
    } else {
        $mode=if($Test -eq 'GLES1') {'--gles1'} else {'--gles2'}
        & (Join-Path $PSScriptRoot 'gles-probe-arm64.exe') $mode $root
        if ($LASTEXITCODE) {throw "GLES failed: $LASTEXITCODE"}
    }
    exit 0
} catch {Write-Host "FAIL: $_";exit 1}
