# R15 isolated x86 validation, 2026-12-11
REDMAGIC 10S Pro / Adreno 830, Windows ARM64, active R14.2 20.15.4.0.
Tested source 98ac9d9c78a1835aae573acb54749dcc19a4fa75; disk SHA256 028a7e90cfc042ccd93ad554784ba6f6499f428a1e69b9567e9c9e236732a7ad; probe archive SHA256 5ebb22a9683b0807141ab816fb3759c31d98a2be6d57c13249694447553b9154.
User-reported device logs:
- x86 Vulkan PASS EXIT_CODE=0; I386 PE, 32-bit process, Adreno 830 vendor 5143, API 1.4.358, private ICD, queue fill/readback 256/256.
- x86 OpenCL PASS EXIT_CODE=0; I386 PE, Qualcomm GPU, exact private clvk/Turnip modules, compiled kernel and readback 256/256.
- x86 GLES1 PASS EXIT_CODE=0; EGL 1.4, ES-CM 1.1, Zink/Turnip, draw and RGBA=255,0,0,255, swap success.
- x86 GLES2 PASS EXIT_CODE=0; ES 3.2 reported, ES2 shaders compiled/linked, draw and RGBA=255,0,0,255, swap success.
No full conformance, system x86 discovery, desktop WGL x86, D3D x86 or game performance claim. Missing optional Vulkan layer registry entries did not prevent these private tests.
