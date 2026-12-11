## 2026-12-11 — R15.3 stable reference

15/15 functional GPU tests passed, three architectures. Sole recommended package; previous releases superseded and retained as build inputs/recovery. No driver bytes changed relative to R15.1. Fresh R15.3 installation subsequently passed all 15 tests on a separate VM on the same device. Rollback pending.

# GPU release changelog

## 2026-12-11 — R13 Unified (20.15.3.0)

- One offline QCOW2 or EXE installs the original R12.2 graphics core and native Zink/EGL/GLES/clvk runtimes.
- Reference-device installation and boot confirmed; system OpenCL, desktop WGL, GLES1 and GLES2 all passed functional tests.
- New INF and test-signed catalog; no replacement of Windows public loader DLLs.
- R12.2 retained as fallback. APK R566 unchanged. x64/x86 graphics, full API conformance and sustained performance remain pending.

[Release](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r13-unified-native-candidate) · [Evidence](docs/VALIDATION-R13.md) · [Source](https://github.com/K9T7/droidvm-gpu-build/tree/50c0c1a98937b3b7277038cc73a3a118656b00d1)

## 2026-12-09 — R12.2

Correct Windows-relative Vulkan ICD manifest, unchanged core binaries, new catalog; Vulkan enumeration and basic rendering validated. [Notes](docs/RELEASE-R12.2.md).

## Earlier R12.1

Installer trust fallback and exact staged package verification; D3D11/D2D pixel tests passed. [Release](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r12-installer-fix1).
