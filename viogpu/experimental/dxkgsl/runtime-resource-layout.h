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
   if (out)
      *out = {};
   if (allocation)
      *allocation = 0;
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   const auto *res = static_cast<const Resource *>(resource.pDrvPrivate);
   if (!out || !allocation || !res || !res->heap || res->heap->device != device ||
       !res->heap->allocation) {
      device->report_error({device->domain.runtime_device}, E_INVALIDARG);
      return;
   }
   const auto info = committed_resource_allocation_info(res->bytes, res->pitch != 0);
   const auto &backing = *res->heap->allocation;
   if (!info.ResourceDataSize || !backing.handle || info.ResourceDataSize > backing.bytes) {
      device->report_error({device->domain.runtime_device}, E_INVALIDARG);
      return;
   }
   // Return the resource requirement, separately from optional extra heap capacity.
   // Queries work while evicted or unmapped and do not change allocation state.
   *out = info;
   *allocation = backing.handle;
}

inline void APIENTRY resource_subresource_info(D3D12DDI_HDEVICE handle,
   D3D12DDI_HRESOURCE resource, UINT subresource, D3D12DDI_SUBRESOURCE_INFO *out)
{
   if (out)
      *out = {};
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   const auto *res = static_cast<const Resource *>(resource.pDrvPrivate);
   if (!out || !res || !res->heap || res->heap->device != device || subresource) {
      device->report_error({device->domain.runtime_device}, E_INVALIDARG);
      return;
   }

   // Every admitted resource is committed, linear, and has exactly one subresource.
   // Its logical extent excludes the 64 KiB heap rounding and any trailing heap space.
   out->RowStride = res->pitch ? res->pitch : res->bytes;
   out->DepthStride = res->bytes;
}

} // namespace droidvm::adreno
