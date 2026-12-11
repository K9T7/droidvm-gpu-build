# R15.3 Unified — stable reference for the tested device

Sole recommended Windows graphics package for REDMAGIC 10S Pro / Adreno 830 under DroidVM. Driver **20.15.5.0**, all 15 functional workloads PASS EXIT_CODE=0 across ARM64, x64 and x86.

[Offline QCOW2](https://github.com/K9T7/droidvm-gpu-build/releases/download/r15.3-unified-validation/Windows-GPU-R15.3-Unified.qcow2) · [EXE](https://github.com/K9T7/droidvm-gpu-build/releases/download/r15.3-unified-validation/DroidVM-GPU-Setup.exe) · [Diagnostic ZIP](https://github.com/K9T7/droidvm-gpu-build/releases/download/r15.3-unified-validation/DroidVM-R15.3-Probes.zip) · [Checksums](https://github.com/K9T7/droidvm-gpu-build/releases/download/r15.3-unified-validation/SHA256SUMS.txt)

No previous GPU driver required on a compatible clean Windows ARM64 guest; existing system Vulkan/OpenCL loaders remain required. Install via SimpleFB, then fully shut down and boot with VirtIO GPU Native Context DRM/KGSL. If 20.15.5.0 already works, use diagnostics only; do not reinstall.

## Validation

| API | ARM64 | x64 | x86 |
|---|---|---|---|
| Vulkan 1.4.358 | PASS | PASS | PASS |
| OpenCL compute | PASS | PASS | PASS |
| Desktop OpenGL (WGL) | PASS | PASS | PASS |
| GLES1 | PASS | PASS | PASS |
| GLES2 | PASS | PASS | PASS |

[Exact evidence](https://github.com/K9T7/droidvm-gpu-build/blob/gpu-3d-build/docs/VALIDATION-R15.3.md). Two full 15/15 runs on separate VMs on the reference device: first on the identical R15.1 signed driver, then following the owner's reported clean R15.3 installation using the installed probes. Fresh-install acceptance passed. Rollback, D3D regressions, long-term stability, other devices and complete API conformance remain pending. GLES tests use private installed EGL/GLES, ES 3.2 reported rather than fully certified. Test-signed, not WHQL.

## Release policy

Earlier GPU versions are superseded and not recommended for new installs. Assets and tags are retained because they are pinned build inputs or recovery artifacts. Do not delete them. R15.3 remains the baseline; future development must preserve it.

Source: 50fdb96590949e4fcc57c3ef8a606e876f1b20a6. QCOW2 SHA256 505557ec368c3b4793965aae7981276393c77fa620032c9e4f4f41a437c34878.
