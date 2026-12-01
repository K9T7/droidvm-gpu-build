/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-copy.h"

namespace droidvm::adreno {

inline bool barrier_state_supported(const RuntimeList &list, const Resource &resource,
                                    D3D12DDI_RESOURCE_STATES state)
{
   switch (state) {
   case D3D12DDI_RESOURCE_STATE_COMMON:
      return !resource.pitch || list.flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   case D3D12DDI_RESOURCE_STATE_COPY_SOURCE:
   case D3D12DDI_RESOURCE_STATE_COPY_DEST:
      return !resource.pitch || list.flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   case D3D12DDI_RESOURCE_STATE_RENDER_TARGET:
      return resource.pitch && list.flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   case D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS:
      return !resource.pitch && resource.heap->allocation->uav_bytes &&
         (list.flags == D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE ||
          list.flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   default:
      return false;
   }
}

// Device::mutex protects the registry and backing metadata for this entire
// validation. An opaque handle is compared to registered slots before use.
inline HRESULT validate_resource_barriers(RuntimeList &list, UINT count,
   const D3D12DDIARG_RESOURCE_BARRIER_0003 *barriers)
{
   if (list.closed || !barriers)
      return E_INVALIDARG;
   if (list.flags != D3D12DDI_COMMAND_QUEUE_FLAG_COPY &&
       list.flags != D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE &&
       list.flags != D3D12DDI_COMMAND_QUEUE_FLAG_3D)
      return DXGI_ERROR_UNSUPPORTED;
   for (UINT i = 0; i < count; ++i) {
      const auto &barrier = barriers[i];
      if (barrier.Flags != D3D12DDI_RESOURCE_BARRIER_FLAG_NONE)
         return DXGI_ERROR_UNSUPPORTED;
      if (barrier.Type != D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION &&
          barrier.Type != D3D12DDI_RESOURCE_BARRIER_TYPE_UAV)
         return DXGI_ERROR_UNSUPPORTED;
      const auto handle = barrier.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION ?
         barrier.Transition.hResource : barrier.UAV.hResource;
      if (barrier.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV &&
          list.flags == D3D12DDI_COMMAND_QUEUE_FLAG_COPY)
         return DXGI_ERROR_UNSUPPORTED;
      // A null UAV resource orders all UAV accesses. A transition needs one
      // specific live resource, including when selecting all subresources.
      if (!handle.pDrvPrivate && barrier.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV)
         continue;
      const auto *resource = find_resource(*list.device, handle.pDrvPrivate);
      if (!resource || !resource->heap || resource->heap->device != list.device ||
          !resource->heap->allocation)
         return E_INVALIDARG;
      if (barrier.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION) {
         const auto &transition = barrier.Transition;
         if ((transition.Subresource && transition.Subresource != UINT32_MAX) ||
             transition.StateBefore == transition.StateAfter)
            return E_INVALIDARG;
         if (!barrier_state_supported(list, *resource, transition.StateBefore) ||
             !barrier_state_supported(list, *resource, transition.StateAfter))
            return DXGI_ERROR_UNSUPPORTED;
      } else if (!barrier_state_supported(list, *resource, D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS)) {
         return DXGI_ERROR_UNSUPPORTED;
      }
   }
   return S_OK;
}

inline void APIENTRY record_barriers(D3D12DDI_HCOMMANDLIST handle, UINT count,
   const D3D12DDIARG_RESOURCE_BARRIER_0003 *barriers)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status) || !count)
      return;
   HRESULT status;
   {
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      status = validate_resource_barriers(*list, count, barriers);
   }
   // Accepted resources have one linear layout. CP_MEMCPY ends each packet
   // with CP_WAIT_MEM_WRITES; mixed-engine batches retire at their boundaries.
   // No state, operation or packet is appended until/unless the complete array
   // validates. Split/aliasing barriers have no such contract and are rejected.
   if (FAILED(status))
      list_error(*list, status);
}

} // namespace droidvm::adreno
