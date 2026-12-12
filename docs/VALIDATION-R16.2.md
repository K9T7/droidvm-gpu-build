# R16.2 unified device validation

Date: 2026-12-12. Reference device: REDMAGIC 10S Pro / Adreno 830, Windows ARM64 under DroidVM.

The device owner reported installing the R16.2 package on a clean Windows guest and supplied the following two diagnostic summaries. The scripts check for the active 20.16.2.0 driver and its expected registration. All 27 reported results passed. These are user-reported diagnostic summaries, not independently collected full runtime logs.

## Exact release provenance

- Source: 875a535655844aeb0ccc7595c900c4c384f61c64
- [Release](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r16.2-d3d-experimental)
- [Successful package and disk build](https://github.com/K9T7/droidvm-gpu-build/actions/runs/48878007299)
- [Checksums](https://github.com/K9T7/droidvm-gpu-build/releases/download/r16.2-d3d-experimental/SHA256SUMS.txt)

## Results

```text
RESULT arm64 d3d9 PASS EXIT_CODE=0
RESULT arm64 d3d10 PASS EXIT_CODE=0
RESULT arm64 d3d11 PASS EXIT_CODE=0
RESULT arm64 d3d12 PASS EXIT_CODE=0
RESULT x64 d3d9 PASS EXIT_CODE=0
RESULT x64 d3d10 PASS EXIT_CODE=0
RESULT x64 d3d11 PASS EXIT_CODE=0
RESULT x64 d3d12 PASS EXIT_CODE=0
RESULT x86 d3d9 PASS EXIT_CODE=0
RESULT x86 d3d10 PASS EXIT_CODE=0
RESULT x86 d3d11 PASS EXIT_CODE=0
RESULT x86 d3d12 PASS EXIT_CODE=0
RESULT arm64 Vulkan PASS EXIT_CODE=0
RESULT x64 Vulkan PASS EXIT_CODE=0
RESULT x86 Vulkan PASS EXIT_CODE=0
RESULT arm64 OpenCL PASS EXIT_CODE=0
RESULT x64 OpenCL PASS EXIT_CODE=0
RESULT x86 OpenCL PASS EXIT_CODE=0
RESULT arm64 OpenGL PASS EXIT_CODE=0
RESULT x64 OpenGL PASS EXIT_CODE=0
RESULT x86 OpenGL PASS EXIT_CODE=0
RESULT arm64 GLES1 PASS EXIT_CODE=0
RESULT x64 GLES1 PASS EXIT_CODE=0
RESULT x86 GLES1 PASS EXIT_CODE=0
RESULT arm64 GLES2 PASS EXIT_CODE=0
RESULT x64 GLES2 PASS EXIT_CODE=0
RESULT x86 GLES2 PASS EXIT_CODE=0
```

Direct3D probes require the expected hardware adapter identity and hardware pass marker; the regression probes require their respective workload markers and successful exit codes. The tests cover D3D9/10/11/12, Vulkan, OpenCL, desktop OpenGL and private EGL/GLES1/2 across ARM64, x64 and x86. They do not establish comprehensive API conformance or universal game compatibility.

## Recommended release

R16.2 is the single recommended unified installer for compatible clean guests, replacing R15.3 as the recommended download. The original release artifacts, certificate and binaries are unchanged. R15.3 and earlier remain historical recovery/build references. R16.3 is a separate installer experiment and is not the recommended version.

The original R16.2 installer rejects pre-existing VirtIO GPU packages; direct upgrade is not supported by this installer. Back up the stopped VM. Test-signed, not WHQL. Rollback, game compatibility, prolonged stability, and broader hardware validation remain unverified.
