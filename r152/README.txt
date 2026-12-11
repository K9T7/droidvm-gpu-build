R15.2 diagnostics-only update for installed R15.1 (driver 20.15.5.0).
No driver, registry, certificate, loader or Windows boot changes.
Keep VirtIO GPU Native Context. Attach R152_PROBES disk; use normal native ARM64 Windows PowerShell (5.1 or 7).
Run Test-Unified.ps1 -Arch x86 -Test Vulkan then -Arch x86 -Test OpenCL. Log TEMP\DroidVM-R152.txt is overwritten each run. Test All without -Arch runs 15 tests.
The system-loader check compares actual mapped NT path against the opened expected architecture-specific system DLL. It still rejects non-system loaders. ARM64 native OpenCL now uses a compiled probe instead of the old PowerShell 7-dependent script; device validation pending.
