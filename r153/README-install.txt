R15.3 Unified validation candidate
Same exact R15.1 signed GPU driver 20.15.5.0; no new certificate or driver binary.
Fresh Windows ARM64 VM: attach QCOW2 as secondary drive, boot SimpleFB,
run setup as administrator, shut down fully, enable VirtIO GPU and boot.
No previous DroidVM GPU installation or network required for a compatible VM.
Existing Windows Vulkan/OpenCL loaders are not replaced.
Existing R15.1 installation: do NOT reinstall; use standalone diagnostics.
Diagnostics: use native Windows PowerShell 5.1 or PowerShell 7, non-elevated.
Run Test-GPU.cmd in installed probes or on the diagnostic-only disk.
Log: %TEMP%\DroidVM-R153.txt. The script copies the summary.
R15.1 clean VM: 13 original tests passed; corrected x86 Vulkan workload
passed 256/256 but exit code was not captured; x86 OpenCL passed 256/256
and exit code zero. GLES tests use installed private EGL/GLES libraries.
This is functional workload validation, not API conformance certification.
R15.3 packaged diagnostics and rollback still require device validation.
