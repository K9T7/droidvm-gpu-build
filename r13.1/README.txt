R13.1 native OpenCL sidecar (experimental)
========================================
Use the existing Windows 11 ARM64 guest with R12.2 (20.15.2.0) and VirtIO GPU.
Back up the VM first. This installs only the tested native clvk user-mode runtime
in Program Files and one registry vendor value. No kernel driver, INF, catalog,
system DLL, Vulkan entry or boot policy is replaced. This is not a WHQL driver.
x64/x86 app support is not validated and not enabled by this native installer.
The source binaries are byte-identical to R13 isolated probes, validated on
Adreno 830 by the reported 256/256 results, including temporary registration.
Actual permanent installation still needs the device test.

Native ARM64 PowerShell 7 as administrator:
  $v = Get-Volume -FileSystemLabel R131_CL
  & "$($v.DriveLetter):\R13OpenCL\Install-OpenCL.ps1"

Then in a NEW normal native ARM64 PowerShell 7:
  & "$env:ProgramFiles\DroidVM-OpenCL-R13.1\Test-OpenCL.ps1"

Rollback (administrator, with disk attached):
  $v = Get-Volume -FileSystemLabel R131_CL
  & "$($v.DriveLetter):\R13OpenCL\Install-OpenCL.ps1" -Action Rollback

Rollback removes only the exact owned registry entry; files remain for recovery.
No automatic reinstall or overwrite. Existing vendor entries are preserved.
Source and original licenses:
https://github.com/K9T7/droidvm-gpu-build/actions/runs/48678480045
https://github.com/sunflower2333/clvk/tree/147b42342ed6cfeb1c41dd3e0db72ae953ad0d27
https://github.com/K9T7/droidvm-gpu-build/tree/a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e
