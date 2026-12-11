# R16 Direct3D baseline — 2026-12-11
Reference R15.3 driver 20.15.5.0, REDMAGIC 10S Pro, Adreno 830, device 1af4:1050.
Pasted log SHA256 bc079ace6c99e19eacc392abd64f629ec41bbc4321ca60d63fcb818a12ec4eb6.
| API | ARM64 | x64 | x86 |
|---|---|---|---|
| D3D9 HAL | PASS 4096/4096 | UNAVAILABLE 8876086a | UNAVAILABLE 8876086a |
| D3D10.1 | PASS FL10_1 4096/4096 | UNAVAILABLE 80004002 | UNAVAILABLE 80004002 |
| D3D11 | PASS FL11_0 clear and shader draw each 4096/4096 | UNAVAILABLE 887a0004 | UNAVAILABLE 887a0004 |
| D3D12 | PASS FL11_0 clear/copy/fence 4096/4096 | UNAVAILABLE 887a0004 | UNAVAILABLE 887a0004 |

Native D3D12 explicit adapter creation FL11_0/11_1 supported; FL12_0/12_1/12_2 not supported. SM6.6 announced by VKD3D-Proton; shader execution not yet verified. D3D9 uses HAL and logs VKD3D, consistent with D3D9On12. All non-native failures precede rendering. No WARP fallback. These are workload checks, not conformance.

R16.1 hypothesis: R15.3's Direct3D INF names ARM64 UMDs only; unlike Vulkan/OpenGL/OpenCL, no x64/x86 D3D UMDs are included. Build independent x64 and x86 UMDs from the existing pinned sources and R12 patches. Bind only the corresponding R15.3 private loader/Turnip aliases. Compilation and PE/export checks are not runtime acceptance. Before integration verify callback ABI compatibility (especially 32-bit), imports, exact existing loader payloads, hybrid ARM64/AMD64 dispatch feasibility, WOW registry slots, signing and rollback. No feature-level override, no kernel replacement, no public DLL replacement. Stable R15.3 stays unchanged. Unsigned CI artifacts must not be installed.
