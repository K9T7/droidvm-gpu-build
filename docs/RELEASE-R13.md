# R13 Unified — validated native ARM64 graphics on Adreno 830

**Recommended experimental external GPU package for the reference device, 2026-12-11.** Unified installer version 20.15.3.0 installed and booted successfully on REDMAGIC 10S Pro. All four installed native API probes passed: OpenCL automatic system-loader discovery and compute (256/256), desktop OpenGL WGL using system OpenGL32.dll and Zink, GLES 1.1 and GLES 2 pixel readback/presentation (ES 3.2 reported). See [test record](https://github.com/K9T7/droidvm-gpu-build/blob/gpu-3d-build/docs/VALIDATION-R13.md).

## Downloads

- [Offline QCOW2](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/Windows-GPU-R13-Unified.qcow2) — 36,438,016 bytes; attach as secondary disk, label WINGPU_R13.
- [Setup.exe](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/DroidVM-GPU-Setup.exe) — same installer; download inside Windows if online.
- [Driver ZIP](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/DroidVM-GPU-driver.zip) · [SHA-256 checksums](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/SHA256SUMS.txt).
- [Android APK R566](https://github.com/K9T7/DroidVM/releases/tag/r566-reference-runtime) · [PT-BR tutorial](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md) · [English tutorial](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.en.md).

QCOW2 SHA-256: `3343ea663507e209944be0faab36af48a186720ed2a4eceaf30d8da9a314df3f`.
Setup SHA-256: `37dee6055ece2f2d3fa231277890965437549763f4392f084b94589d21dfd0cb`.

Back up the stopped VM. Boot SimpleFB, run Setup.exe as administrator, shut down Windows fully and re-enable VirtIO GPU Native Context DRM/KGSL. No separate R13.1 installation is needed. If R13.1 was installed permanently, roll back that sidecar first. Verify 20.15.3.0 and run the installed API probes. [R12.2 recovery package](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r12-vulkan-fix2-retry).

Original R12.2 kernel/D3D/Vulkan binaries and manifest preserved; new INF and test-signed catalog; Zink/EGL/GLES and clvk added. No public Windows loader DLL replaced. [Exact package source](https://github.com/K9T7/droidvm-gpu-build/tree/50c0c1a98937b3b7277038cc73a3a118656b00d1) · [Successful CI](https://github.com/K9T7/droidvm-gpu-build/actions/runs/48685383341). Release assets and tag unchanged; notes updated after the device tests.

Experimental prerelease, not WHQL. ARM64 application tests only. ES 3.2 version is reported, not full conformance; desktop GL maximum unmeasured. D3D12 FL12_0/12_1 not established, native x64/x86 app graphics and sustained stability unverified. Standalone Vulkan/D3D tests were on earlier releases; other phones not validated.
