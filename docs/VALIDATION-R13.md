# R13 Unified — device validation, 2026-12-11

Reference device: REDMAGIC 10S Pro / Qualcomm Adreno 830, Windows 11 ARM64 guest, R566 Android APK, Crosvm host R13, VirtIO GPU Native Context DRM/KGSL. User-reported functional tests (not an independent conformance or performance certification).

## Exact release identity

- [R13 Unified release](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r13-unified-native-candidate) (tag retained for existing links)
- [Exact source](https://github.com/K9T7/droidvm-gpu-build/tree/50c0c1a98937b3b7277038cc73a3a118656b00d1) — commit `50c0c1a98937b3b7277038cc73a3a118656b00d1`; development branch `work/r13-unified-native`.
- [CI run 48685383341](https://github.com/K9T7/droidvm-gpu-build/actions/runs/48685383341): completed successfully.
- Windows driver version 20.15.3.0; new INF and test-signed catalog, not WHQL.
- Base R12.2 SYS, Direct3D and Vulkan binaries and corrected Vulkan manifest preserved by the packaging workflow. Native Zink/EGL/GLES from Mesa git-d69aa548d9, clvk from 147b42342ed6cfeb1c41dd3e0db72ae953ad0d27, compiler runs via x64 emulation.
- Native OpenGL ICD registered through display INF; OpenCL registered in the existing Windows loader's vendor key. No replacement of Windows public loader DLLs.
- Active package reported: `virtio_wddm_rs.inf_arm64_d6e4c46080a4f9e5`. DriverStore suffix may vary across installations.

## Reported results after unified installation

| Test | Evidence | Result |
|---|---|---|
| Windows adapter | Qualcomm Adreno 830 (DroidVM, unofficial build), 20.15.3.0, Status OK | PASS |
| OpenCL | Windows system loader, Adreno 830 selected, 256/256 integer values validated after dispatch/readback | PASS |
| Desktop OpenGL | System32\\OPENGL32.dll, WGL pixel format 39, Zink on Adreno 830, RGBA 255,0,0,255, GL_ERROR=0, exact Mesa module in DriverStore | PASS |
| OpenGL ES 1.1 | EGL window/context, fixed-function triangle, pixel readback and swap | PASS |
| OpenGL ES 2 | EGL window/context, shader compile/link, triangle, pixel readback and swap; ES 3.2 reported | PASS |

Selected log excerpts supplied by the reference-device owner, not reconstructed full logs:

```text
Name          : Qualcomm Adreno 830 (DroidVM, unofficial build)
DriverVersion : 20.15.3.0
Status        : OK

GPU=Adreno (TM) 830 (raytracing disabled) VENDOR=Qualcomm
OPENCL_GPU_COMPUTE_PASS 256/256 values
SYSTEM_OPENCL_REGISTERED_PASS
EXIT_CODE=0

SYSTEM_OPENGL=C:\Windows\SYSTEM32\OPENGL32.dll
PIXEL_FORMAT=39 FLAGS=0x00008225
GL_RENDERER=zink Vulkan 1.4(Adreno (TM) 830 (raytracing disabled) (MESA_TURNIP))
RGBA=255,0,0,255 GL_ERROR=0
MESA_ICD=C:\Windows\System32\DriverStore\FileRepository\virtio_wddm_rs.inf_arm64_d6e4c46080a4f9e5\viogpu_gl_arm64.dll
PASS --system architecture=arm64
SYSTEM_OPENGL_WGL_PASS
EXIT_CODE=0

GL_VERSION=OpenGL ES-CM 1.1 Mesa 26.3.0-devel (git-d69aa548d9)
center RGBA=255,0,0,255
PASS --gles1 architecture=arm64 (64-bit process)
EXIT_CODE=0

GL_VERSION=OpenGL ES 3.2 Mesa 26.3.0-devel (git-d69aa548d9)
center RGBA=255,0,0,255
PASS --gles2 architecture=arm64 (64-bit process)
EXIT_CODE=0
```

Both GLES tests reported EGL 1.4, successful eglSwapBuffers, EGL_SUCCESS (0x3000) and GL_NO_ERROR (0x0000) at the tested stages. The Vulkan loader discovered the preserved PnP manifest and selected Adreno 830; missing optional layer entries did not prevent success.

## Scope and remaining work

Four of four installed native API probes passed. This is not full OpenGL ES 3.2 conformance, desktop GL version coverage, OpenCL conformance, x64/x86 graphics support or a performance benchmark. The test compiler's x64 execution does not establish x64 OpenCL application support. Previous Vulkan 1.4.358 cube demonstration was on R12.2; previous Direct3D 11/Direct2D pixel tests were on R12.1. D3D12 default-adapter creation on R12.2 passed FL 11_0/11_1, failed FL 12_0/12_1; rendering and explicit-adapter validation remain pending. Retest standalone Vulkan and D3D on R13, test normal applications, sustained performance and rollback. Other devices and clean OS installation not revalidated.

[Earlier GPU validation and media](https://github.com/K9T7/DroidVM/blob/universal/docs/GPU-VALIDATION.md) · [Installation PT-BR](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md) · [English](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.en.md) · [R12.2 recovery](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r12-vulkan-fix2-retry).
