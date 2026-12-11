# R15.1 clean-VM validation, corrected x86 workloads (R15.2 probes)
User device logs 2026-12-11, active driver 20.15.5.0.
- Original 13/15 tests passed; the two x86 public-loader checks initially rejected logical System32 paths.
- R15.2 Vulkan x86: mapped and expected NT paths both SysWOW64/vulkan-1.dll, PE 0x14c; system loader identity PASS; PnP turnip-wow.json; exact installed x86 Turnip; queue fill and readback 256/256 PASS. The diagnostic reported a blank exit code and therefore FAIL; exit status pending direct confirmation.
- R15.2 OpenCL x86: mapped and expected NT paths both SysWOW64/opencl.dll, PE 0x14c; system loader identity PASS; exact installed clvk and Turnip; kernel compile, compute/readback 256/256 PASS; direct EXIT_CODE=0. NativeCommandError in Windows PowerShell reflected Mesa informational stderr.
- All 15 workloads have functional success evidence, but not a single clean 15/15 automated run yet. No claim of full conformance or Direct3D x86 support.
- R15.3 keeps every signed R15.1 driver member and certificate byte-identical; uses pinned R15.2 probes and replaces the process-capture harness. Clean install/rollback and full diagnostics need validation.
