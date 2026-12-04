# Native buffer descriptors and one UAV table

The prototype supports CBV/UAV payloads in the `CBV_SRV_UAV` heap type, CPU
descriptor copying, and one bounded native compute UAV table. Its
`OpenAdapter12` reports zero public DDI versions.

CBVs store a live buffer GPU address and byte extent. Addresses and sizes must
be 256-byte aligned, sizes are nonzero and at most 64 KiB, and the range must
fit an actual resource's logical span. Composed buffer alias offsets are
respected; heap rounding is excluded. CBV shader loads are not implemented.

UAVs store a live resource's allocation identity, address, extent, element
stride and format. Supported buffer payloads are structured strides from 4 to
2048 in multiples of 4, raw R32_TYPELESS and typed R32_UINT. Counters, texture
UAVs and other formats are rejected. The range must fit both the resource and
its actual UAV-enabled backing span. Native compute table execution admits
only the four-byte stride consumed by the current scalar SM5 compiler slice.
Typed null CBVs/UAVs can be stored and copied; dispatch through a null UAV is
rejected. SRV and sampler creation are not added.

CPU-visible heaps and heaps with both CPU/shader visibility have separate live
device registries. CPU handles address registered payload ranges and must be
aligned and contained in the correct heap type. They have raw address semantics
and no historical identity after an address is reused. GPU descriptor handles
are distinct monotonically assigned opaque tokens, so CPU addresses, foreign
heaps, destroyed heaps and old tokens after heap recreation cannot bind a table.
The existing RTV range/copy algorithm now supplies a shared template: preflight
every source and destination, check matching totals, snapshot payloads, then
write destinations. Sources must be CPU-only buffer descriptor heaps; shader
visible sources are rejected. Source overwrite does not change an earlier copy.

Descriptors hold weak backing identity. They do not pin resources or rely on
runtime-owned resource slots remaining readable. Table dispatch checks that
the backing is still live and uses the descriptor's byte length as an
additional native store bound. Resource lifetime through execution remains the
caller's responsibility, as for the existing root-UAV path.

The compute root subset is one descriptor-table range containing one UAV at
register u0, space zero, table offset zero or APPEND. `SetDescriptorHeaps`
accepts one owned shader-visible buffer heap; `SetComputeRootDescriptorTable`
requires a GPU token in that exact heap. The prototype **snapshots the table's
descriptor when Dispatch is recorded**. It does not implement execution-time
volatile descriptor updates. Changing the bound heap invalidates the table;
root signature changes and `ClearRootArguments` clear both forms of root
argument. Direct root UAV operation remains separately supported. Full D3D12
descriptor semantics and ordinary system-runtime admission remain incomplete.

Run the standalone WDK cross-build from the repository root.

```sh
python3 viogpu/experimental/dxkgsl/build.py \
  --compiler /path/to/llvm-mingw/bin/aarch64-w64-mingw32-clang++ \
  --wdk-include /path/to/wdk/include \
  --output /path/to/output/build
```

The added `DxKgslBufferDescriptorContract1201.exe` uses real WDK declarations
and exact callback typedef assertions. It performs no KMT or GPU operation.
Its expected result is 53 checks, zero failures, 17 controlled device errors
and twelve controlled command-list errors. The same assertions run locally
against exact production descriptor and recording bodies with explicit Linux
platform types and WDK declarations extracted from the installed header:

```sh
python3 viogpu/experimental/dxkgsl/build-host-descriptor-checks.py \
  --wdk-header /path/to/wdk/include/wdkum/d3d12umddi.h \
  --output /path/to/output/host
```

The local ASan/UBSan run passed all 45 controls, including CBV alias bounds,
foreign/type/alignment/range failures, mixed copies, stale backing and GPU
tokens, descriptor-bounded dispatch recording and the direct root-UAV baseline.
Three negative source mutations were caught by independent assertions: removed
descriptor byte limits, shader-visible copy sources, and GPU token reuse.
This modeled execution is separate from Windows ABI and GPU execution evidence.

The compute candidate links against the retained native shader objects and
Mesa compiler libraries used by the existing experimental profile:

```sh
python3 viogpu/experimental/dxkgsl/build-compute-candidate.py \
  --compiler /path/to/llvm-mingw/bin/aarch64-w64-mingw32-clang++ \
  --wdk-include /path/to/wdk/include \
  --shader-artifacts /path/to/native-shader-artifacts \
  --mesa-build /path/to/mesa-arm64-build \
  --dxbc-headers /path/to/dxbc-spirv \
  --output /path/to/output/compute
```

This build records the hashes of the supplied compiler objects and static
libraries. Six standalone ARM64 targets and the compute DLL and probe
cross-built successfully. The AMD64 binaries built with actual WDK declarations
passed 45 buffer descriptor checks and 21 RTV checks in Wine 9.0.

On the existing guarded Windows/KGSL fixture flow, use the compute DLL and probe
together. Plain invocation remains the direct-root UAV control. Add
`--compute-descriptor-table` to create a UAV, copy it with both descriptor-copy
DDIs, replace both sources with null UAVs, bind the copied GPU descriptor and
dispatch. Combine it with `--compute-bounded` to retain the 4096-byte resource
while limiting the view to six words; a 2x3x2 dispatch must change exactly those
six and preserve every remaining word. `--compute-repeat` exercises twelve
cached executions. The descriptor-table variants await Windows and KGSL
execution.

## Compute on a direct queue

The native compute recorder accepts both COMPUTE and DIRECT/3D command lists.
COPY lists and combined queue-type flags remain rejected before an operation
is appended. Root UAV and descriptor-table output keep the same byte bounds
on either supported list type. Add `--compute-direct` to an existing guarded
compute probe invocation to select a matching DIRECT queue, allocator and list;
it combines with the descriptor, root-data, bounded-view and replay modes.
This probe variant has no Windows/KGSL execution receipt yet.

The host ordering check reuses the WDK descriptor fixture and extracts the exact
recording, copy batching and mixed-operation scheduler bodies. Its modeled
transport checks copy -> dispatch -> copy order, every input/output/readback
word including guards, list replay, and failure propagation:

```sh
python3 viogpu/experimental/dxkgsl/build-host-operation-checks.py \
  --wdk-header /path/to/wdk/include/wdkum/d3d12umddi.h \
  --output /path/to/new/output
```

Release and ASan/UBSan passed 51 ordering checks. Three generated-source
mutations that refuse DIRECT, dispatch before the producer copy, or omit the
trailing copy each fail their intended assertion. The descriptor fixture passes
53 checks with its three earlier negative controls. Shader execution and KMT
are modeled in the ordering fixture; this proves the host scheduler contract
and does not establish GPU ordering or public D3D12 runtime admission.
