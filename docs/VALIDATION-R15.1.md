# R15.1 clean VM validation

Original source d80c1994f71d73c2d595f86ea748dd30368d63dd. Driver 20.15.5.0. Disk SHA256 6d1f7622c7ad0befb478d503b5c5f8cc84582abfcf1b35ef88e104f3b72e64c0.
User reports clean VM install, no prior GPU package. PowerShell 7 was needed for the original test harness, not the installer.

```
RESULT arm64 Vulkan PASS EXIT_CODE=0
RESULT x64 Vulkan PASS EXIT_CODE=0
RESULT x86 Vulkan FAIL EXIT_CODE=1
RESULT arm64 OpenCL PASS EXIT_CODE=0
RESULT x64 OpenCL PASS EXIT_CODE=0
RESULT x86 OpenCL FAIL EXIT_CODE=1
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

Both x86 failures: I386 32-bit executable, ARCH_CHECK_PASS, then FAIL not Windows system loader, before any Vulkan or OpenCL API call. This indicates rejection by the original diagnostic path assertion, not a demonstrated runtime failure. Exact mapped system loader and full x86 workloads still require retest. GLES probes use installed private EGL/GLES; public EGL registration and full ES3.2 conformance are not claimed. Rollback remains untested.
