R15.1 Unified experimental — ARM64, x64, x86
Backup stopped VM. Boot SimpleFB; attach auxiliary QCOW2; run setup as administrator. Completely shut down, enable VirtIO Native Context DRM/KGSL, boot.
Supports clean install or verified R13/R14.2 upgrade. Driver version 20.15.5.0. Driver payload offline, no repair download. Existing Windows public Vulkan/OpenCL loaders are not installed/replaced; missing loaders may prevent public API discovery and are logged. x86 system discovery untested.
Run native non-elevated PowerShell 7: cd "$env:ProgramFiles\DroidVM-GPU-R151\probes"; pwsh -NoProfile -File .\Test-Unified.ps1 -Test All.
Rollback via SimpleFB only; retains earlier packages. Test signing and local test certificate required; not WHQL.
