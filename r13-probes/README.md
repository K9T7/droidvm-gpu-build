# R13 isolated API probes (NOT A DRIVER INSTALLER)

This is the first R13 experiment, not an upgrade to R12.2. It deliberately does not replace kernel drivers, Windows system DLLs, registry values, Vulkan ICD registration, APK or QCOW2. Back up the VM before a graphics workload; a GPU hang may still require shutdown. Run in ordinary native ARM64 PowerShell 7 (not elevated), with R12.2 active. The test scripts only write logs and clipboard locally.

Extract the archive to a short path such as C:\R13Probe. Run:
```powershell
cd C:\R13Probe
pwsh -NoProfile -File .\Test-R13.ps1 -Test OpenCL
```
If it passes, it proves clvk source compilation, dispatch and verified integer readback on Adreno 830 using the active R12.2 Vulkan ICD. It does not prove installed system OpenCL registration. The compiler is x64 emulated; compute must use the enumerated GPU, not CPU.

Then, independently, run:
```powershell
pwsh -NoProfile -File .\Test-R13.ps1 -Test GLES2
```
This exercises a private older Mesa Zink/Turnip payload, pixel readback and presentation; it is NOT the R12.2 Turnip build, nor system OpenGL. If it fails, preserve the log; don't change installed drivers. LoadOnly and GLES1 are additional diagnostic modes.

Sources: prior independently successful OpenGL and OpenCL package/ABI jobs in [run 47587660809](https://github.com/K9T7/droidvm-gpu-build/actions/runs/47587660809) (overall run failed final joint package validation). Exact artifact ZIP hashes are pinned; source receipts and PE machine identities checked. [Driver package/probe source](https://github.com/K9T7/droidvm-gpu-build/tree/a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e), [Mesa build](https://github.com/K9T7/droidvm-mesa-build/actions/runs/47586382696), [clvk source](https://github.com/sunflower2333/clvk/tree/147b42342ed6cfeb1c41dd3e0db72ae953ad0d27). Upstream component licenses apply. Original source artifacts are unchanged; no official certification or system integration is implied.

The stable reference download remains R12.2. Do not install anything from this test bundle into System32 or Driver Store.
