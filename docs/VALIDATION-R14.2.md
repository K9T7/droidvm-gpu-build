# R14.2 Unified device acceptance — 2026-12-11

Reference device: REDMAGIC 10S Pro / Adreno 830, Windows ARM64 under DroidVM, driver 20.15.4.0. User-reported summary after running installed Test-Unified.ps1 -Test All in native non-elevated PowerShell 7, with private Vulkan overrides removed by the harness.

```text
RESULT x64 Vulkan PASS EXIT_CODE=0
RESULT arm64 OpenCL PASS EXIT_CODE=0
RESULT x64 OpenCL PASS EXIT_CODE=0
RESULT arm64 OpenGL PASS EXIT_CODE=0
RESULT x64 OpenGL PASS EXIT_CODE=0
RESULT arm64 GLES1 PASS EXIT_CODE=0
RESULT x64 GLES1 PASS EXIT_CODE=0
RESULT arm64 GLES2 PASS EXIT_CODE=0
RESULT x64 GLES2 PASS EXIT_CODE=0
```

## Exact test context

- Original candidate: r14.2-unified-x64-candidate, source ce692969017e6020e3c69da1c3c747e586351c55.
- Tested disk SHA256 d88fa37e685b4dd66911d93302cc1bc2bdc3a9d1740f27e3be21f2104532543c.
- Initial installation staged oem21.inf successfully, then failed migrating the R13 OpenCL vendor entry.
- Recovery script at e5b7a8ca9179862cf169fc5edebec9680477615d/r142/Repair-R142.ps1 returned REPAIR_PASS before VirtIO boot.
- Nine probe results above were obtained after that repair, not after a clean install of the R14.2.1 rebuilt installer.
- R14.2.1 fixes the registry-key recreation bug. Its disk SHA256 c6fb8aadd826eebf828c97c3a44e22f35e3c3f78701feddd43894ec132e28832. Published; fresh upgrade and rollback are not device-tested.

The installed harness exercises system Vulkan x64 queue fill/readback, native and x64 system OpenCL compute, native and x64 system WGL rendering, and installed private EGL/GLES1/GLES2 draw/readback/present. GLES2 is a shader-based test, not full ES 3.2 conformance. Native standalone Vulkan was not exercised by this particular harness. No x86, new D3D, full game compatibility, performance or extended stability claim. R13 remains recovery baseline; preserve existing VM backup.
