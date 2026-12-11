R14.2 Unified x64 integration candidate (20.15.4.0)
Experimental upgrade from installed R13 Unified ONLY. Backup stopped VM.
Boot SimpleFB; install as administrator; shut down fully; enable VirtIO GPU.
Retains R13 package and replaces its owned OpenCL registration with hybrid ICD.
New PnP hybrid Vulkan/OpenGL proxy selects native or x64 backend; tested R14.1
x64 Turnip/clvk/Zink copied byte-for-byte. Native Turnip alias uses exact R13
core binary. No system public DLL replaced. System loader availability,
hybrid registration, x64 WGL and native regression tests still unverified.
In normal native ARM64 PowerShell 7 run Program Files\DroidVM-GPU-R142\probes\Test-Unified.ps1 -Test All.
If failure, use SimpleFB and uninstall R14.2 only; prior R13 vendor restored.
Keep R13 installed; do not uninstall R13 while R14.2 is active. Rollback not
device-tested; restore backup if needed. No x86 or new Direct3D support claim.

R14.2.1 installer fix: do not recreate the OpenCL vendor key. If original R14.2 already staged, use Repair-R142.ps1 instead of this installer. No graphics binary changes.
