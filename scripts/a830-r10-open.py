from pathlib import Path
import sys
root = Path(sys.argv[1])
def edit(path, old, new):
    p = root / path
    s = p.read_text()
    if s.count(new) == 1:
        return
    if s.count(old) != 1:
        raise SystemExit(f'R10 anchor mismatch: {path}')
    p.write_text(s.replace(old, new, 1))
edit('dxvk.h', "HRESULT DXVK_IDXGIVkInteropDevice1_CreateTexture2DFromVkImage(ID3D11Device1 *device, const D3D11_TEXTURE2D_DESC1* pDesc, VkImage vkImage, ID3D11Texture2D **ppTexture2D);", "HRESULT DXVK_IDXGIVkInteropDevice1_CreateTexture2DFromVkImage(ID3D11Device1 *device, const D3D11_TEXTURE2D_DESC1* pDesc, VkImage vkImage, ID3D11Texture2D **ppTexture2D);\nHRESULT DXVK_IDXGIVkInteropDevice1_OpenTexture2DFromVkImage(ID3D11Device1 *device, const D3D11_TEXTURE2D_DESC1* pDesc, VkImage vkImage, ID3D11Texture2D **ppTexture2D);")
edit('dxvk.cpp', '#include <d3d11_fence.h>', '#include <d3d11_fence.h>\n#include <d3d11_texture.h>')
edit('dxvk.cpp', "\n}\n\n}\n", "\n}\n\nHRESULT DXVK_IDXGIVkInteropDevice1_OpenTexture2DFromVkImage(ID3D11Device1 *device, const D3D11_TEXTURE2D_DESC1* pDesc, VkImage vkImage, ID3D11Texture2D **ppTexture2D) {\n    HRESULT hr = DXVK_IDXGIVkInteropDevice1_CreateTexture2DFromVkImage(device, pDesc, vkImage, ppTexture2D);\n    if (FAILED(hr) || !ppTexture2D || !*ppTexture2D)\n        return hr;\n    // The WDDM OpenResource path aliases a producer's existing backing.\n    // Shared images are handed off in GENERAL by DXVK. Do not mark that\n    // existing content undefined merely because the consumer has a new VkImage.\n    auto texture = static_cast<dxvk::D3D11Texture2D *>(*ppTexture2D);\n    auto image = texture->GetCommonTexture()->GetImage();\n    if (image && image->info().shared && image->info().layout == VK_IMAGE_LAYOUT_GENERAL) {\n        image->trackLayout(image->getAvailableSubresources(), VK_IMAGE_LAYOUT_GENERAL);\n        static volatile LONG count;\n        if (InterlockedIncrement(&count) <= 32)\n            dxvk::Logger::info(\"A830-R10-OPEN: preserve existing shared image layout GENERAL\");\n    }\n    return hr;\n}\n\n}\n")
p = root / 'resource.c'
s = p.read_text()
start = s.index('void APIENTRY virtio_wddm_open_resource(')
end = s.index('void APIENTRY virtio_wddm_destroy_resource(', start)
section = s[start:end]
old = "        hr = DXVK_IDXGIVkInteropDevice1_CreateTexture2DFromVkImage(device->base.pDev1, &desc, resource->image, &tex);"
new = "        hr = DXVK_IDXGIVkInteropDevice1_OpenTexture2DFromVkImage(device->base.pDev1, &desc, resource->image, &tex);"
if section.count(new) != 2:
    if section.count(old) != 2 or section.count(new):
        raise SystemExit('R10: expected two existing-resource imports')
    p.write_text(s[:start] + section.replace(old,new) + s[end:])
print('A830-R10: preserve shared image layout only on OpenResource')
