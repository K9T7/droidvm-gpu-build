R16 Direct3D baseline probes — diagnostic only
Run on the existing R15.3 VM, VirtIO GPU active. No driver, registry, certificate,
host runtime or Windows system file modification. Do not install another driver.
Use native ARM64 Windows PowerShell 5.1 or 7, ordinary non-elevated session.
Run: powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Test-Direct3D.ps1
Log: %TEMP%\DroidVM-R16-Direct3D.txt.
12 combinations: D3D9 HAL clear+readback, D3D10.1 clear+readback,
D3D11 clear + shader draw/readback, D3D12 explicit adapter feature-level
queries and clear/copy/fence/readback, on ARM64, x64, x86.
Exact hardware adapter 1AF4:1050 required; no WARP fallback.
UNAVAILABLE indicates an unavailable API/adapter/feature, not a pass.
A successful D3D12 clear is not full D3D12 shader or game support.
No performance benchmark. The separate --warp-ci control is not hardware evidence.
