from pathlib import Path
import sys
root = Path(sys.argv[1])
patches = [
    ('dxgi.c', "HRESULT APIENTRY virtio_wddm_resolve_shared_resource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pArgs) {\n    TRACE();\n    return S_OK;\n}", "HRESULT APIENTRY virtio_wddm_resolve_shared_resource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pArgs) {\n    TRACE();\n    if (!pArgs || !pArgs->hDevice)\n        return E_INVALIDARG;\n    VIRTIO_WDDM_Device *device = (void *) pArgs->hDevice;\n    if (!device->base.pCtx1 || !device->base.pCtx4 || !device->base.pPresentFence)\n        return E_FAIL;\n\n    /* Ownership handoff / GDI interop: submit and complete outstanding\n     * producer commands before returning success. Reuse the same bounded\n     * CPU fence wait as Present; no cross-process fence is fabricated. */\n    HRESULT hr = virtio_wddm_sync_with_present_context(device);\n    static _Atomic unsigned int count = 0;\n    if (atomic_fetch_add_explicit(&count, 1, memory_order_relaxed) < 16 || FAILED(hr))\n        INFO(\"A830-R8-SHARED: ResolveSharedResource hr=0x%08lx\", hr);\n    return hr;\n}"),
    ('device.c', "        ERROR(\"%s: pfnDeallocateCb failed: 0x%08lx\", __FUNCTION__, hr);", "        ERROR(\"%s: pfnDeallocateCb failed: 0x%08lx\", __FUNCTION__, hr);\n        INFO(\"A830-R8-FREE: allocation=0x%08x kmres=0x%08x hr=0x%08lx\",\n             alloc->hAllocation, alloc->hKMResource, hr);"),
]
pending = []
for name, old, new in patches:
    p = root / name
    s = p.read_text()
    if s.count(new) == 1:
        continue
    if s.count(old) != 1:
        raise SystemExit(f'R8: anchor missing or ambiguous in {name}')
    pending.append((p, s.replace(old, new, 1)))
for p, s in pending:
    p.write_text(s)
print('A830-R8: shared resolve synchronization and deallocation diagnostics')
