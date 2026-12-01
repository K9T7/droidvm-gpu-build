/* SPDX-License-Identifier: MIT */
#pragma once

// The including translation unit provides Device and Resource from runtime-copy.h.
namespace droidvm::adreno {

inline bool supported_committed_alignment(uint64_t alignment)
{
   return !alignment || alignment == heap_alignment;
}

inline D3D12DDI_RESOURCE_ALLOCATION_INFO committed_resource_allocation_info(uint64_t bytes, bool image)
{
   D3D12DDI_RESOURCE_ALLOCATION_INFO info{};
   if (!bytes || bytes > (UINT32_MAX & ~(heap_alignment - 1)))
      return info;
   info.ResourceDataAlignment = heap_alignment;
   info.ResourceDataSize = (bytes + heap_alignment - 1) & ~(heap_alignment - 1);
   info.Layout = image ? D3D12DDI_TL_UNDEFINED : D3D12DDI_TL_ROW_MAJOR;
   return info;
}

inline void APIENTRY existing_resource_allocation_info(D3D12DDI_HDEVICE handle,
   D3D12DDI_HRESOURCE resource, D3D12DDI_RESOURCE_ALLOCATION_INFO *out, D3DKMT_HANDLE *allocation)
{
   if (out) *out = {};
   if (allocation) *allocation = 0;
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device) return;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      const auto *res = find_resource(*device, resource.pDrvPrivate);
      if (out && allocation && res && res->heap && res->heap->allocation) {
         const auto info = committed_resource_allocation_info(res->bytes, res->pitch != 0);
         const auto &backing = *res->heap->allocation;
         if (info.ResourceDataSize && backing.handle && res->offset <= backing.bytes &&
             info.ResourceDataSize <= backing.bytes - res->offset) {
            *out = info;
            *allocation = backing.handle;
            status = S_OK;
         }
      }
   }
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

inline void APIENTRY resource_subresource_info(D3D12DDI_HDEVICE handle,
   D3D12DDI_HRESOURCE resource, UINT subresource, D3D12DDI_SUBRESOURCE_INFO *out)
{
   if (out) *out = {};
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device) return;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      const auto *res = find_resource(*device, resource.pDrvPrivate);
      if (out && res && !subresource) {
         // Offset is relative to this logical resource, not the backing heap.
         out->RowStride = res->pitch ? res->pitch : res->bytes;
         out->DepthStride = res->bytes;
         status = S_OK;
      }
   }
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

} // namespace droidvm::adreno
