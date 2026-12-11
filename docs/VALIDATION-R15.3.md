# R15.3 complete automated device validation

Date: 2026-12-11. Reference device: REDMAGIC 10S Pro / Adreno 830, Windows ARM64 under DroidVM. Driver version 20.15.5.0, Status OK.

The user ran the R15.3 diagnostic ZIP against the existing R15.1 installation on the previously clean VM with VirtIO GPU active. This is not a fresh installation of the R15.3 EXE. The R15.3 installer preserves the original signed R15.1 package; its diagnostics and process capture are updated.

## Exact release provenance

- R15.3 source: 50fdb96590949e4fcc57c3ef8a606e876f1b20a6
- Release: r15.3-unified-validation
- Diagnostics ZIP SHA256: 3627536e73af8d035833fb95ef26b168a18ebd05542ca21be24d3e9c8559cca8
- QCOW2 SHA256: 505557ec368c3b4793965aae7981276393c77fa620032c9e4f4f41a437c34878
- Original R15.1 driver ZIP SHA256: 13ef03be5b755e81ec61b143d2cebc0740362dd64e5d9b75a13b996ec3938d09
- SHA256 of user-supplied pasted log bytes: a597ade0ef882bcf10f11df2a9070ae499c2faa144bc808a702e7e410026bddb

## Results

```text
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

All 15 workloads and process exit codes passed in a single run. The prior empty exit-code issue is resolved.

- Vulkan: public system loader mapped image matches expected NT path, correct PE machine on ARM64/AMD64/I386, GPU Adreno 830 vendor 0x5143, API 1.4.358, correct installed ICD, queue fill/readback 256/256 per architecture.
- OpenCL: same loader identity checks, exact installed clvk and Turnip modules, compiled kernel execution and readback 256/256 per architecture.
- OpenGL desktop: system OpenGL32.dll, Zink/Turnip, correct installed Mesa ICD, RGBA=255,0,0,255 and GL_ERROR=0 on each architecture.
- GLES1 and GLES2: installed private EGL/GLES libraries, EGL 1.4, correct hardware renderer, pixel readback RGBA=255,0,0,255, swap and cleanup successful. GLES1 reports ES-CM 1.1; GLES2 shader workload reports ES 3.2. This is not full ES 3.2 conformance.
- Missing optional Vulkan layer registry entries produced warnings but did not prevent device discovery or workloads. PnP manifest discovery succeeded without private environment overrides.

## Second run — fresh R15.3 installation (2026-12-11)

The device owner reported creating another clean VM and installing R15.3, then ran the installed R15.3 probes using the supplied native Windows PowerShell command. The new log, independently inspected from the uploaded text, contains 15 distinct RESULT lines, all PASS EXIT_CODE=0, with driver 20.15.5.0 and adapter status OK. Vulkan and OpenCL each completed 256/256 on all three architectures; all WGL/GLES tests passed. The second run has distinct runtime context addresses from the earlier log.

- Pasted log SHA256: b21530bfafa17642aaa602b72ec0ee1291a42ff85c5ec96aaddf05d4d603fa30
- Fresh install acceptance: PASS (device-owner report plus successful installed diagnostic run).
- Two full 15/15 runs on separate VMs on the same reference device; this is not multi-device validation.
- GPU Copy and Huge Pages were requested for this run; the guest API log does not independently establish those host settings. Earlier owner report confirms GPU Copy worked and toggling Huge Pages resolved a starting issue; no performance comparison or permanent fix established.
- No change to the release binaries, catalog or certificate.

## Remaining acceptance

Rollback, longer stability/performance testing, game compatibility and expanded Direct3D tests remain pending. The R15.1 fresh-install path has prior device evidence; R15.3 retains its signed package. The existing system Vulkan/OpenCL loaders are required. No WHQL or independent API conformance claim. Keep the working VM backup.
