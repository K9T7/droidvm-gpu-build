# Native compute root constants and b0 reads

This isolated candidate starts at personal-branch checkpoint
`92d3881e8fb3afd3dc74e3ea8add967e79deacfd`. It adds root constants and real
constant-buffer reads to the current native compute slice. System DDI
advertisement remains zero. No installed route, device state or central tree
was changed.

The old root forms remain: no parameters for graphics, or one u0 direct UAV or
single-entry UAV table for compute. A two-parameter compute root keeps that
same output at parameter zero and adds b0/space zero at parameter one. Input
may be 1–16 root DWORDs, a direct root CBV, or a single-entry CBV table. Other
registers, visibility, root layouts and flags remain rejected.

Both single and multiple root-constant setters support partial updates, track
which DWORDs were initialized, reject invalid ranges before writing, and
require the declared words before Dispatch. Root changes, clear and command
list reset discard the state. Dispatch captures an independent value snapshot.
The native compiler specializes those words into immediate values, and the
queue's code cache compares the complete root snapshot before reusing code.

Direct CBVs resolve their aligned GPU address against live logical resource
ranges, capped at 64 KiB. CBV tables retain the existing typed heap/token and
weak-backing validation and their exact descriptor extent. Dispatch snapshots
the address and bounds, while the shader reads the actual buffer contents on
the GPU at execution time. This does not read CBV contents on the CPU or turn
them into root constants. The input allocation is a READ reference; a shared
input/output backing receives one combined READ|WRITE reference.

Compute DXBC translation now maps u0 to set zero/binding zero and b0 to binding
one, independent of declaration order. Graphics retains its previous mapping.
The original compiler entry is a wrapper around the same guarded path with no
b0 input. CBV lowering admits only static, aligned 32-bit loads of one to four
components within the supplied b0 extent. It lowers them to native global
loads or recorded root-word immediates. The existing one-store u0 checks and
per-store range guards remain. b1, other resources, counters, arbitrary memory
loads and general constant-buffer indexing remain outside this slice.

The root/descriptor metadata snapshot occurs when Dispatch is recorded;
execution-time descriptor replacement is not implemented. Resource lifetime
through queue completion remains the caller's responsibility. These contracts
do not establish public D3D12 runtime admission or complete shader support.

The new executable `DxKgslRootDataContract1201.exe` uses actual WDK types and
callback typedef assertions. Its 25 controls check partial updates, invalid
write atomicity, uninitialized roots, recorded snapshots, clear/root changes,
direct CBV bounds and table identity. The AMD64 executable passed all 25 under
local Wine; the same exact functions passed Linux ASan/UBSan with two deliberate
source mutations caught. The existing 45-case descriptor suite and its three
mutations still pass. Seven standalone ARM64 targets built in `standalone02`.

`DxKgslRootDataCompiler1201.exe` exercises the real DXBC→SPIR-V→NIR→IR3 compiler.
The AMD64/Wine run in `compiler-x64-05` passed ten controls, including legacy u0,
two distinct root-word machine programs, real bounded CBV load generation,
missing/short/misaligned input rejection and b1 refusal. Disassembly contains
two `ldg.u32` reads followed by the guarded UAV store. ARM64 compiler/packet
objects and the compiler test rebuilt from candidate source in
`compiler-arm64-03`; they use the retained Mesa static libraries. This is
compiler execution and cross-build evidence, with no GPU execution claim.

From this workspace, build the current ARM64 compiler objects and token header
into a new output directory:

```sh
python3 reference/codes/dx-kgsl-root-data-20261201-01/build-root-data-compiler.py \
  --mesa-build artifacts/opengl-providers-20261128-01/build-fd-arm64 \
  --shader-artifacts artifacts/dx-kgsl-bringup-20261201-01 \
  --dxbc-source vkd3d-umd-port/subprojects/dxil-spirv/subprojects/dxbc-spirv \
  --dxbc-library artifacts/dx-kgsl-bringup-20261201-01/dxbc-arm64/libdxbc_spv.a \
  --output artifacts/dx-kgsl-root-data-20261201-01/compiler-arm64-next
```

This workspace helper generates the b0/u0 shader tokens from the retained
`vkd3d-umd-port/tests/shaders/command/headers/conditional_rendering.h` fixture.
Keep the previous `shader-probe-dxbc-tokens.h`, `graphics-probe-dxbc-tokens.h`
and `dxbc-arm64/` library directory alongside the new compiler objects when
passing that directory as `--shader-artifacts` to `build-compute-candidate.py`.
The final matching artifacts are already assembled in `compiler-arm64-03`:

```sh
python3 reference/codes/dx-kgsl-root-data-20261201-01/build-compute-candidate.py \
  --compiler /home/sunf/droidvm-repos/artifacts/toolchains/llvm-mingw-20261006-ucrt-ubuntu-22.04-x86_64/bin/aarch64-w64-mingw32-clang++ \
  --wdk-include /home/sunf/winarm64-toolchain/inc \
  --shader-artifacts artifacts/dx-kgsl-root-data-20261201-01/compiler-arm64-03 \
  --mesa-build artifacts/opengl-providers-20261128-01/build-fd-arm64 \
  --dxbc-headers vkd3d-umd-port/subprojects/dxil-spirv/subprojects/dxbc-spirv \
  --output artifacts/dx-kgsl-root-data-20261201-01/compute-next
```

The actual compute pair is under `compute04`. All source, compiler objects,
generated shader tokens, libraries and PE identities have retained hash
receipts under `artifacts/dx-kgsl-root-data-20261201-01/`.

On the original guarded WDK/KGSL flow, run each mode with a separate receipt:
`--compute-root-constants`, `--compute-cbv`, and `--compute-cbv-table`. The first
uses mixed single/multiple setters. The other two allocate an independent CBV
buffer; table mode copies the CBV and binds it beside the copied UAV. The shader
reads `{7, 0x1357abcd}` from b0 and writes that value at u0 word seven. The
fixture checks every output word and the entire unchanged input/guard region.
`--compute-bounded` restricts the UAV to six words and must preserve all output
words. `--compute-repeat` replays twelve times. Constants mode expects four
allocations/releases; CBV modes expect five. These hardware modes are built
and ready, but were not executed by this worker.
