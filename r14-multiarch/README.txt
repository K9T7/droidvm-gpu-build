R14 multiarch probes — experimental, NOT an installer
Requires active R13 Unified 20.15.3.0 on Adreno 830, native ARM64 PowerShell 7
without administrator elevation. Attach disk as secondary, use VirtIO GPU.
Run Test-R14.ps1 -Arch x64 -Test All first; then x86.
Individual tests: Vulkan, OpenCL, GLES1, GLES2.
Vulkan validates actual submitted buffer fill and readback, OpenCL executes
a GPU kernel and checks 256 integers. GLES validates rendering and swap.
Each architecture uses older private Turnip Mesa git-d69aa548d9, not the
registered R13 native ICD. Process-only overrides; no registry or system DLL
changes. Compiler remains x64 for both architectures. No system ICD or WGL
compatibility claim; no D3D claim. Test-only release, not a production driver.
CI verifies package and executable machine, not GPU operation. Device tests
are required. Back up stopped VM first; if a probe hangs, it has a process
timeout; a GPU/guest hang may still require shutting down the VM.
Logs in TEMP; summary copied to clipboard when available.
