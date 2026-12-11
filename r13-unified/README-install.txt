DroidVM GPU R13 Unified - experimental native ARM64
One setup contains unchanged R12.2 kernel, D3D11/12 and Vulkan binaries,
native Zink/EGL/GLES and clvk. New INF version 20.15.3.0 and test-signed
catalog. Desktop OpenGL native ICD is experimental. No system DLL replaced.
No x64/x86 graphics support claim. D3D12 feature levels unchanged.
Back up the stopped VM, boot SimpleFB, install as administrator, fully shut
down, select VirtIO GPU Native Context DRM/KGSL and boot.
In normal ARM64 PowerShell 7 run Test-Unified.ps1 -Test OpenCL and -Test OpenGL
from Program Files\DroidVM-GPU-R13\probes. GLES1/GLES2 also available.
If boot fails switch to SimpleFB. Uninstall R13 from Apps in SimpleFB;
retains R12.2 package, certificates and boot policy. Device validation pending.
Original authors anonymix007 and DroidVM team. See LICENSE.txt and upstream
sources github.com/Droid-VM/mesa and github.com/sunflower2333/clvk.
