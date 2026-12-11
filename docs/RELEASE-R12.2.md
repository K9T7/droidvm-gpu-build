# R12.2 — Vulkan fix validated on REDMAGIC 10S Pro

Historical experimental external GPU package; retained for recovery after [R13 Unified](RELEASE-R13.md). Previously recommended for R566 + Crosvm R13 on the reference device. Driver version 20.15.2.0, WDDM 2.0, test-signed, not WHQL. SYS/DLL bytes preserved from R12.1; Windows-relative ICD manifest corrected, INF updated and catalog regenerated.

- [QCOW2 offline](https://github.com/K9T7/droidvm-gpu-build/releases/download/r12-vulkan-fix2-retry/Windows-GPU-R12.qcow2) — SHA-256: 0cd62be8d33d9cf3a918113dacd45fbc3bea15bae99e87d7927ccea1ab396552
- [Setup.exe](https://github.com/K9T7/droidvm-gpu-build/releases/download/r12-vulkan-fix2-retry/DroidVM-GPU-Setup.exe) · [All checksums](https://github.com/K9T7/droidvm-gpu-build/releases/download/r12-vulkan-fix2-retry/SHA256SUMS.txt)
- [APK R566](https://github.com/K9T7/DroidVM/releases/tag/r566-reference-runtime) · [Tutorial PT-BR](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md) · [English](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.en.md)
- [R12.1 rollback](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r12-installer-fix1)

Device tests: installation and automatic Vulkan instance creation passed; Adreno 830 enumerated with Vulkan 1.4.358 via Mesa Turnip; Vulkan Cube rendered and animated. R12.2 D3D12 default-adapter creation passed at FL 11_0/11_1, failed 12_0/12_1. D3D11/Direct2D pixel tests were on R12.1; R12.2 retest pending. Native OpenGL not validated; OpenCL returned -1001. Other phones, sustained stability and gaming compatibility remain unverified. [Detailed evidence](https://github.com/K9T7/DroidVM/blob/universal/docs/GPU-VALIDATION.md).

Use external QCOW2 or Setup.exe, not the obsolete disk embedded in the unchanged R566 APK. Back up first, install in SimpleFB, shut Windows down completely, then enable compatible VirtIO GPU / Native Context DRM-KGSL. Windows image not included.
