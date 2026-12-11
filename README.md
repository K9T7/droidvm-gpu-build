# Gunyah Windows guest drivers for DroidVM

> **Current recommended experimental package / Pacote recomendado: R13 Unified (20.15.3.0).** [QCOW2 offline](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/Windows-GPU-R13-Unified.qcow2) · [Setup.exe](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/DroidVM-GPU-Setup.exe) · [Checksums](https://github.com/K9T7/droidvm-gpu-build/releases/download/r13-unified-native-candidate/SHA256SUMS.txt) · [Release](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r13-unified-native-candidate) · [Android R566 + host R13](https://github.com/K9T7/DroidVM/releases/tag/r566-reference-runtime).
>
> Validated 2026-12-11 on REDMAGIC 10S Pro: installed adapter OK; four installed native API probes passed (system OpenCL 256/256, system desktop WGL, GLES1.1, GLES2). Zink/Turnip hardware rendering; ES 3.2 reported. [Evidence](docs/VALIDATION-R13.md) · [Release notes](docs/RELEASE-R13.md).
>
> [Tutorial PT-BR](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md) · [English guide](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.en.md) · [R12.2 recovery](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r12-vulkan-fix2-retry). Use the external unified installer, not the old APK-embedded R12; no separate OpenCL installer needed.
>
> Test-signed prerelease, not WHQL. ARM64 probes only; D3D/Vulkan standalone validation from earlier builds; other devices, x64/x86, full API conformance and sustained tests pending. [Exact released source](https://github.com/K9T7/droidvm-gpu-build/tree/50c0c1a98937b3b7277038cc73a3a118656b00d1) · [Build](https://github.com/K9T7/droidvm-gpu-build/actions/runs/48685383341). The historical experimental driver branch below is not the validated R13 release source.

## R13 Unified quick start

1. Back up the stopped VM. Boot Windows in SimpleFB with VirtIO GPU temporarily disabled.
2. Download the QCOW2 above, attach as secondary disk, open WINGPU_R13 and run DroidVM-GPU-Setup.exe as administrator (or download the EXE inside Windows). Roll back permanent R13.1 sidecar first, if installed.
3. Fully shut down Windows, enable VirtIO GPU Native Context DRM/KGSL, then boot. Verify version 20.15.3.0.
4. Run the included native ARM64 PowerShell 7 probes from Program Files\\DroidVM-GPU-R13\\probes (OpenCL, OpenGL, GLES1, GLES2). See [full tutorial](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md).

This fork ports the Windows guest drivers to the **Gunyah protected VM**
platform (DroidVM: Windows 11 ARM64 running under crosvm + the Gunyah
hypervisor on an Android phone), on top of upstream virtio-win.

## How it works

The DroidVM Native Context product path targets an unprotected VM. Ordinary
VirtIO buffers use the upstream nonpaged/contiguous allocation path, while the
full viogpu miniport receives ordinary guest RAM from VidMm and describes those
pages to VirtIO GPU with standard scatter/gather backing.

- **WDF drivers** (vioinput, ...) are routed centrally by
  `VirtIO/WDF` (Dma.c / VirtIOWdf.c).
- **viogpu** contains the Windows Native Context full-miniport source for the
  Turnip/crosvm path. `RenderOnly=1` selects a Win8/WDDM 1.2 render-only
  registration with zero display topology; `RenderOnly=0` preserves the
  legacy Win7/WDDMv1 display registration. The conditional registration change
  has only local source/ABI validation; Windows/KMT/Host/GPU runtime remains
  unverified, so no package containing it is approved for installation.

## Driver status

Legend:
* ✨ new driver added by this fork
* ✅ ported and verified
* ⚠️ ported but not yet verified 
* ❌ not ported
* 🚫 explicitly unsupported and rejected

| Driver | Status | Notes |
|---|:---:|---|
| pvmpower.sys | ✨ | PSCI shutdown/reboot bridge<br> detect S5 `ShutdownType` and launch gunyah hypercall to shutdown/restart the VM |
| viostor | ✅ | stock VirtIO path |
| NetKVM | ✅ | stock VirtIO path |
| vioinput | ✅ | via the VirtIO-WDF routing; in daily use (VNC input) |
| vioscsi | ✅ | stock VirtIO path |
| vioserial | ⚠️ | VirtIO-WDF routing in place, untested on a pVM |
| viorng | ⚠️ | VirtIO-WDF routing in place, untested on a pVM |
| viosock | ⚠️ | VirtIO-WDF routing in place, untested on a pVM |
| Balloon | ⚠️ | VirtIO-WDF routing in place, untested on a pVM |
| viomem | ⚠️ | VirtIO-WDF routing in place, untested on a pVM |
| viofs | ⚠️ | VirtIO-WDF routing in place, data path unreviewed |
| viogpu | ⚠️ | Native Context full miniport has a locally validated conditional WDDM 1.2 render-only path and remains runtime-unverified/do-not-install |
| pvpanic | ❌ | not ported |
| fwcfg  | ❌ | not ported |
| ivshmem | ❌ | not ported |
| viocrypt | ❌ | not ported |
| pciserial | ❌ | not ported |


---

# KVM/QEMU Windows guest drivers (virtio-win) #

This repository contains KVM/QEMU Windows guest drivers, for both
paravirtual and emulated hardware. The code builds and ships as part
of the virtio-win RPM on Fedora and Red Hat Enterprise Linux, and the
binaries are also available in the form of distribution-neutral ISO
and VFD images. If all you want is use virtio-win in your Windows
virtual machines, go to the
[Fedora virtIO-win documentation][fedora-virtio]
for information on obtaining the binaries.

If you'd like to build virtio-win from sources, clone this repo and
follow the instructions in [Building the Drivers][wiki-building].
Note that the drivers you build will be either unsigned or test-signed
with Tools/VirtIOTestCert.cer, which means that Windows will not load
them by default. See [Microsoft's driver signing page][ms-signing]
for more information on test-signing.

If you want to build cross-signed binaries (like the ones that ship in
the Fedora RPM), you'll need your own code-signing certificate.
Cross-signed drivers can be used on all versions of Windows except for
the latest Windows 10 with secure boot enabled. However, systems with
cross-signed drivers will not receive Microsoft support.

If you want to produce Microsoft-signed binaries (fully supported,
like the ones that ship in the Red Hat Enterprise Linux RPM), you'll
need to submit the drivers to Microsoft along with a set of test
results (so called WHQL process). If you decide to WHQL the drivers,
make sure to base them on commit eb2996de or newer, since the GPL
license used prior to this commit is not compatible with WHQL.
Additionally, we ask that you make a change to the Hardware IDs so
that your drivers will *not* match devices exposed by the upstream
versions of KVM/QEMU. This is especially important if you plan to
distribute the drivers with Windows Update, see the 
[Microsoft publishing restrictions][ms-publishing] for more details.

[fedora-virtio]:https://docs.fedoraproject.org/en-US/quick-docs/creating-windows-virtual-machines-using-virtio-drivers/index.html
[wiki-building]:https://virtio-win.github.io/Development/Building-the-drivers-using-Windows-11-24H2-EWDK
[ms-signing]:https://docs.microsoft.com/en-us/windows-hardware/drivers/install/installing-test-signed-driver-packages
[ms-publishing]:https://docs.microsoft.com/en-us/windows-hardware/drivers/dashboard/publishing-restrictions
- - - -
