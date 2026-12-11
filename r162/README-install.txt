R16.2 experimental Direct3D package (20.16.2.0)
For a separate clean Windows ARM64 test VM only. Preserve R15.3 and backup.
New x64 and x86 DXVK/VKD3D UMDs, ARM64X dispatch, WOW registration.
Original R15.3 SYS, native UMDs and all Vulkan/OpenGL/OpenCL payloads byte-identical.
New test-signed catalog. No Windows system DLL replacement; no feature-level override.
Install from SimpleFB, shut down fully, enable VirtIO GPU Native Context DRM/KGSL.
Run installed Test-Direct3D.ps1 (12 tests) and Test-Unified.ps1 (15 regression tests)
using native Windows PowerShell, non-elevated. Logs in %TEMP%.
Experimental, no device validation. Do not install on the working stable VM.
