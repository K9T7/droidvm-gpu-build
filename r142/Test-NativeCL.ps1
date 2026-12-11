param([Parameter(Mandatory=$true)][string]$Root)
$ErrorActionPreference='Stop'
Add-Type -Path (Join-Path $PSScriptRoot 'OpenCLProbe.cs')
[R13CL]::Run("$env:SystemRoot\System32\OpenCL.dll")
$backend=Join-Path $Root 'viogpucl_arm64.dll'
if(@([Diagnostics.Process]::GetCurrentProcess().Modules|Where-Object {$_.FileName -ieq $backend}).Count -ne 1){throw 'Wrong native OpenCL backend'}
Write-Host 'SYSTEM_NATIVE_OPENCL_PASS'
