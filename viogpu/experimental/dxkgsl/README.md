# Native DirectX over KGSL prototype

This source checkpoint implements an experimental Windows ARM64 D3D12 UMD
backend that emits Adreno commands through VIOGPU WDDM and the host KGSL path.
It does not create a Vulkan device or queue. It is separate from the packaged
drivers and is not added to the solution, INF files, installer or API routes.

`OpenAdapter12` deliberately advertises **zero supported DDI versions**.
The supplied queue probe calls the WDK callback tables directly. Passing that
probe demonstrates the tested native submission slice; ordinary application
`D3D12CreateDevice`, full FL11_0, swap chains, Present and DWM remain unverified.
Do not register these DLLs as the system D3D12 provider.

## Included milestone

The checkpoint preserves the `allocator-r0-3b403842` prototype source. Its
controlled guest test validated allocator recording contention, forbidden
allocator resets, stale-list rejection without submission, a three-copy chain
with 1,536 readback bytes and page guards, cross-queue monitored fences, and
balanced allocation/context cleanup. The matching compute test translated SM5
tokens to native IR3 and completed twelve cached 2x3x2 dispatches with exact
output and guards. These are bounded WDK/KMT/KGSL results, not system runtime
admission or complete DirectX support.

`dependencies.json` binds the source files to the original build manifest.
Twenty-two imported runtime, packet, shader-translation and probe files match
that manifest exactly. Four additional source inputs are retained with their
own hashes. No binary or machine-specific runner is checked in.

The current implementation includes committed buffers and linear RGBA/BGRA
targets, coherent mapping and residency, device-owned allocation domains,
copy/compute/graphics queues, list/allocator epochs, root argument clearing,
CPU RTV descriptor copies, and a bounded graphics/SM5 subset. Unsupported
contracts remain rejected; the feature set must not be inferred from the
number of populated callback table slots.

## Reproducible standalone copy build

Requirements:

* Python 3.10 or newer.
* LLVM-MinGW with `aarch64-w64-mingw32-clang++` and `llvm-readobj` in the same
  directory. The validation toolchain was LLVM-MinGW 20261006 UCRT,
  Clang/LLD 23.1.3. Preserve the compiler executable's target-specific symlink
  name when invoking it.
* A locally installed Windows SDK/WDK include tree with `wdkum`, `shared`,
  `wdkshared` and `um` subdirectories. No Microsoft headers are redistributed.
  The exact DDI headers are pinned by SHA-256 in `dependencies.json`;
  `d3d12umddi.h` is
  `d338e00bbd079cfed42434b5bd8cb9c658238cfe22747fb7d3b7cff3a3cabc28`.
  This checkpoint uses the R0 `_0003` core/list and `_0001` queue definitions.

From the repository root, supply paths for your installations and a new output
directory:

```sh
python3 viogpu/experimental/dxkgsl/build.py \
  --compiler /path/to/llvm-mingw/bin/aarch64-w64-mingw32-clang++ \
  --wdk-include /path/to/windows-includes \
  --output viogpu/experimental/dxkgsl/out/copy01
```

The build verifies source/header hashes and the zero-version guard, then creates
`viogpud3d12_kgsl.dll`, `DxKgslRuntimeQueue1201.exe` and the CPU-only
`DxKgslRtvContract1201.exe`. It records compiler, commands, warnings, output
hashes, ARM64 PE identity and imports in `build.json` and individual logs. The
RTV contract target uses `-Werror`; the unchanged runtime/transport sources
retain two known warnings about a copy-profile unused parameter and a
pointer-width range check. No build step executes a Windows program, accesses
a device or installs a DLL. `--check-only` validates pins without compiling.

## Transport dependency

`transport/` contains the seven-file standalone WDDM transport closure from
[sunflower2333/mesa b36366b53c17cc55c84df7b756b45fb6e4e4e8fa](https://github.com/sunflower2333/mesa/commit/b36366b53c17cc55c84df7b756b45fb6e4e4e8fa),
under their original MIT notices. Their original paths and hashes are listed
in `dependencies.json`. The upstream commit was publicly addressable when this
checkpoint was prepared; the tracked closure permits building without that
checkout or any network access.

`TU_HAS_WDDM` is not defined by the standalone target. The transport file also
contains conditional Vulkan driver code, which is excluded from this build.
The original validation checkout had unrelated metadata-import changes.
Comparing the full optimized ARM64 assembly, including static data, confirmed
that its standalone transport and the clean pinned transport are identical.
No uncommitted transport patch is needed for this copy target.

The transport includes the private VIOGPU ABI; successful execution requires
a compatible Native Context KMD and host backend. The prototype does not change
the repository's active KMD, Mesa submodule or dependency pins.

## Shader compiler source boundary

The compute/graphics source is preserved for review, including the original
`shader-compiler-probe.c`, `dxbc-compute.cpp` and native packet builder. Its
validated build used Mesa NIR/IR3 at source commit
`3e50dd4ba4f941fcb4ddeb91d0cbd688cabfdb4a` with additional unpublished Windows
provider configuration and generated headers/static libraries. The DXBC
translator came from the `subprojects/dxil-spirv/subprojects/dxbc-spirv` tree
`017be78c1f6782e22b90dd746578949ba9643d82` in vkd3d-proton
`d00db1ad837bbd3e673268f4d2b278c4e3520308`.

`dependencies.json` records these origins. This standalone build deliberately
does not consume unpublished compiler objects or promise a reproducible shader
rebuild. Closing that dependency/configuration boundary is a separate source
milestone. The native runtime and copy target require no VKD3D/DXVK runtime,
Mesa compiler build or Vulkan loader.

## Buffer aliases

The standalone copy profile supports resource-only R0 creation with
`ReuseBufferGPUVA` for ordinary committed buffers. A child has its own
logical extent and offset, while sharing the existing WDDM allocation.
The last surviving resource or heap releases that allocation. This supports
nested aliases and destruction of the original resource before submission.
The graphics and compute profile still requires per-resource GPUVA ranges
before it can support these aliases.

Run `DxKgslRuntimeQueue1201.exe --buffer-alias` beside the built copy DLL
to verify the real WDDM callback path. On the ARM64 guest, the fixture
destroyed and overwrote the parent and intermediate alias slots before
recording, copied 1,536 bytes in one retired submission, checked all 512 KiB
of source and destination backing including guards, and released all three
allocations. The build also produces a CPU-only alias contract fixture.
