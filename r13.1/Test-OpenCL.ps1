param([switch]$Child)
$ErrorActionPreference='Stop'
if ([Runtime.InteropServices.RuntimeInformation]::ProcessArchitecture -ne 'Arm64') {throw 'Use native ARM64 PowerShell 7.'}
if (!$Child) {
    $log=Join-Path $env:TEMP 'DroidVM-R13.1-OpenCL.txt'
    & (Get-Command pwsh).Source -NoProfile -File $PSCommandPath -Child 2>&1 | Tee-Object -FilePath $log
    $rc=$LASTEXITCODE
    Add-Content -LiteralPath $log "EXIT_CODE=$rc"
    try {Get-Content -LiteralPath $log -Raw | Set-Clipboard} catch {}
    Write-Host "LOG=$log"
    exit $rc
}
try {
    $expected=Join-Path $env:ProgramFiles 'DroidVM-OpenCL-R13.1'
    if ($PSScriptRoot -ine $expected) {throw 'Run the installed copy in Program Files.'}
    $vendor=Join-Path $expected 'opencl\viogpucl_arm64.dll'
    $key=Get-Item 'HKLM:\SOFTWARE\Khronos\OpenCL\Vendors'
    if ($key.GetValueKind($vendor) -ne 'DWord' -or $key.GetValue($vendor) -ne 0) {throw 'Installed ICD entry not enabled'}
    Remove-Item Env:OCL_ICD_FILENAMES,Env:OCL_ICD_VENDORS,Env:VK_DRIVER_FILES,Env:VK_ICD_FILENAMES,Env:VK_ADD_DRIVER_FILES,Env:VK_LOADER_DRIVERS_SELECT,Env:VK_LOADER_DRIVERS_DISABLE -ErrorAction SilentlyContinue
    $env:VK_LOADER_DEBUG='error,warn,driver'
    Write-Host "REGISTERED_ICD=$vendor"
    Add-Type -Path (Join-Path $expected 'OpenCLProbe.cs')
    [R13CL]::Run("$env:SystemRoot\System32\OpenCL.dll")
    $loaded=@([Diagnostics.Process]::GetCurrentProcess().Modules | Where-Object {$_.ModuleName -ieq 'viogpucl_arm64.dll' -and $_.FileName -ieq $vendor})
    if ($loaded.Count -ne 1) {throw 'Expected exact registered native clvk module not observed.'}
    Write-Host 'SYSTEM_OPENCL_REGISTERED_PASS'
    exit 0
} catch {Write-Host "FAIL: $_";exit 1}
