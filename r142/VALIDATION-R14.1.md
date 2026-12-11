# R14.1 x64 validation — 2026-12-11

Reference Adreno 830, Windows ARM64 with R13 Unified 20.15.3.0. All four isolated x64 tests reported exit code 0. Original R14 failed GPU enumeration with an older WDDM transport; R14.1 rebuilt the private x64 Turnip using the R13-compatible source and R4 synchronization patches, and corrected the WOW64 architecture check.

| Test | Log evidence |
|---|---|
| Vulkan | IMAGE_MACHINE=0x8664 ARCH_CHECK_PASS; Adreno 830 vendor=0x5143 api=1.4.358; VULKAN_QUEUE_FILL_PASS 256/256 architecture=x64 |
| OpenCL | Qualcomm Adreno 830; x64 clvk and private loader; OPENCL_GPU_COMPUTE_PASS 256/256 architecture=x64 |
| GLES1 | Zink Vulkan 1.4 on MESA_TURNIP; ES-CM 1.1; center RGBA=255,0,0,255; swap success; PASS --gles1 architecture=x64 |
| GLES2 | ES 3.2 reported; shader compile/link and draw; correct red pixel; swap success; PASS --gles2 architecture=x64 |

Tested artifact release r14.1-aligned-x64-probes; source 8e0260cdb142ac0d77c58a9d6af97789a1b9cd98; ZIP SHA256 f7a5926513cf41870def1beb7c8a4b1f4fcba2faf27323fb14e1e3e026f88ae9. User-reported device logs. These are isolated runtimes, not system-wide ICD acceptance, full API conformance, x64 WGL, Direct3D or x86 validation. R13 recommended stable experimental package unchanged.
