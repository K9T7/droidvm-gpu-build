# Independent R0 heap candidate

This candidate starts from the published native checkpoint
`0d79f77813ea26c4ba2a627919ed7648b7e23450`. It admits a null resource description
to the existing heap size/create/destroy DDI callbacks. The supported initial
subset is an explicit nonzero 64 KiB multiple, at most `0xffff0000` bytes, L0,
buffer heaps, node mask zero or one, alignment zero or 64 KiB, and the existing
CPU page properties. Resource inference via zero/UINT64_MAX size requires a
resource description and remains exclusive to the committed path.

An independent heap has no runtime resource handle or resource private object.
It uses the existing allocation-domain/paging path, associates no KMT resource,
and releases the individual allocation handle. All live heap objects are
registered with their device. Create rejects duplicate handles; Map, Unmap,
residency and destroy resolve the registry before dereferencing a heap handle.
Committed heaps register the exact paired resource pointer, which destroy must
match. A failed allocation/residency attempt rolls back through the existing
allocator. A failed release leaves its allocation in the device cleanup map.

The zero-public-version guard remains in place. This does not implement placed
resources, resource-only aliases, shared/opened heaps, GPU descriptors, system
runtime admission or complete D3D12 heap support.

The existing `build.py` now builds a fourth ARM64 target,
`DxKgslHeapContract1201.exe`. It uses fake WDK allocation/paging callbacks and
never opens a KMT or GPU device. It checks independent allocation association,
duplicate/foreign/stale handles, nested map, mismatched destroy, residency
failure rollback, failed release retention and committed-path association and
cleanup. The two callback function pointer signatures are checked against the
WDK typedefs. The expected result is 16 checks, zero failures, four allocation
releases and four deliberately reported callback errors. Windows execution is
still required; cross-compilation alone does not establish the result.

`DxKgslRuntimeQueue1201.exe --heap-only`, alongside the candidate DLL, performs
actual callback/KMT allocation of 64 KiB and 128 KiB heaps. It verifies nested
mapping, locked-evict rejection, duplicate-object residency deduplication,
eviction and MakeResident with paging-fence wait, every stored word after
residency, and individual-handle destruction without any resource association.
The expected final counters are allocated=2, released=2, paged=4, evicted=4,
owner contexts created=1/destroyed=1 and zero remaining errors. This mode does
not record or submit a GPU command list. Run the existing ordinary copy mode
separately for committed-resource and queue regression.

The isolated build receipts and patch against the published checkpoint are
under `artifacts/dx-kgsl-heap-only-20261201-01/`. No central source, package,
registry route or device state was changed by this worker.
