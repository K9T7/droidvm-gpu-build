R15 isolated x86 probes — diagnostic only
Active R14.2 20.15.4.0 required. Attach as secondary disk (R15_PROBES), VirtIO GPU active.
Normal native ARM64 PowerShell 7: Test-R15.ps1 -Arch x86 -Test Vulkan first.
The x86 ICD is a fresh 32-bit build of the validated R12.2/R13 transport
revision and R4 patches; compile-time ABI checks are preserved. Historical
x86 Zink/clvk runtimes; compiler remains x64. No registry or installed
driver changes. 32-bit VA, pointer ABI and GPU execution unvalidated.
Test Vulkan, OpenCL, GLES1, GLES2 separately. Logs TEMP\DroidVM-R15-x86.txt.
Backup stopped VM first. WDDM debug enabled for fault localization.
