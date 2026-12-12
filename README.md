# Gunyah Windows guest drivers for DroidVM

> **Stable reference / Versão estável de referência: R16.2 Unified (20.16.2.0).** [QCOW2 offline](https://github.com/K9T7/droidvm-gpu-build/releases/download/r16.2-d3d-experimental/Windows-GPU-R16.2-Experimental.qcow2) · [Setup.exe](https://github.com/K9T7/droidvm-gpu-build/releases/download/r16.2-d3d-experimental/DroidVM-GPU-Setup.exe) · [Checksums](https://github.com/K9T7/droidvm-gpu-build/releases/download/r16.2-d3d-experimental/SHA256SUMS.txt) · [Release](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r16.2-d3d-experimental).
>
> Validated 2026-12-12 on REDMAGIC 10S Pro: 27/27 reported tests, all EXIT_CODE=0. Direct3D 9/10/11/12, Vulkan, system OpenCL, desktop OpenGL and installed private GLES1/2 on ARM64, x64 and x86. [Evidence](docs/VALIDATION-R16.2.md) · [Release notes](https://github.com/K9T7/droidvm-gpu-build/releases/tag/r16.2-d3d-experimental).
>
> [Tutorial PT-BR](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md) · [English guide](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.en.md). Follow the R16.2-specific steps below if the general guides mention an older version. No previous GPU driver or repair download required. R15.3 and older GPU releases are superseded, retained for build reproducibility and recovery; R16.3 is an experimental installer, not the recommended download.
>
> Test-signed, not WHQL. One reported clean R16.2 guest passed all 27 probes. Direct upgrade is blocked by this installer; rollback, real-game compatibility, broader hardware and prolonged stability remain pending. The original release tag and filenames retain their experimental naming; the tested artifacts are unchanged. [Exact release source](https://github.com/K9T7/droidvm-gpu-build/tree/875a535655844aeb0ccc7595c900c4c384f61c64) · [Build](https://github.com/K9T7/droidvm-gpu-build/actions/runs/48878007299). The default branch's experimental driver source below is not the validated release source.

## R16.2 quick start

1. Back up the stopped VM. Boot a compatible clean Windows guest in SimpleFB.
2. Attach the external QCOW2, open WINGPU_R162 and run DroidVM-GPU-Setup.exe as administrator. No previous driver installation required; existing VirtIO GPU packages are not supported by this installer.
3. Fully shut down Windows and enable VirtIO GPU Native Context DRM/KGSL. Verify version 20.16.2.0 and status OK.
4. Run Test-Direct3D.ps1 and Test-Unified.ps1 in Program Files\DroidVM-GPU-R162\probes with VirtIO active, using native ARM64 PowerShell (non-elevated for Test-Unified.ps1); logs %TEMP%\DroidVM-R162-Direct3D.txt and %TEMP%\DroidVM-R162-Regression.txt.
5. If version 20.16.2.0 already works, do not reinstall. Run the installed probes to verify the current installation.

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
