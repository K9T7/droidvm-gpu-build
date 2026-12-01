/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-copy.h"

#include <algorithm>

namespace droidvm::adreno {

struct ResidencyBatch {
   std::vector<Allocation *> allocations;
   std::vector<D3DKMT_HANDLE> handles;

   HRESULT collect(Device &device, UINT count, const D3D12DDI_HANDLE_AND_TYPE *objects, bool evict)
   {
      if (count && !objects)
         return E_INVALIDARG;
      try {
         allocations.reserve(count);
         for (UINT i = 0; i < count; ++i) {
            if (!objects[i].Handle)
               return E_INVALIDARG;
            const HeapStorage *heap;
            if (objects[i].Type == D3D12DDI_HT_HEAP)
               heap = find_heap(device, objects[i].Handle);
            else if (objects[i].Type == D3D12DDI_HT_0012_RESOURCE) {
               const auto *resource = find_resource(device, objects[i].Handle);
               heap = resource ? resource->heap : nullptr;
            }
            else
               return DXGI_ERROR_UNSUPPORTED;
            if (!heap || heap->device != &device || !heap->allocation->handle)
               return E_INVALIDARG;
            auto *allocation = heap->allocation;
            if (allocation->resident != evict)
               continue;
            if (evict && allocation->locked)
               return DXGI_ERROR_INVALID_CALL;
            allocations.push_back(allocation);
         }
         std::sort(allocations.begin(), allocations.end(),
                   [](const Allocation *a, const Allocation *b) { return a->address < b->address; });
         allocations.erase(std::unique(allocations.begin(), allocations.end()), allocations.end());
         handles.reserve(allocations.size());
         for (const auto *allocation : allocations)
            handles.push_back(allocation->handle);
      } catch (const std::bad_alloc &) {
         return E_OUTOFMEMORY;
      }
      return S_OK;
   }

   void set_resident(bool value) const
   {
      for (auto *allocation : allocations)
         allocation->resident = value;
   }
};

inline HRESULT APIENTRY page_in_heaps(D3D12DDI_HDEVICE handle, D3D12DDIARG_MAKERESIDENT_0001 *request)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !request || request->NumAdapters != 1 || !request->pRTPagingQueue ||
       !request->pRTPagingQueue[0].handle || !request->pPagingFenceValue ||
       (request->Flags.Value & ~3u) || ((request->Flags.Value & 2u) && !(request->Flags.Value & 1u)))
      return E_INVALIDARG;
   request->WaitMask = 0;
   request->pPagingFenceValue[0] = 0;
   if (!device->page_in_cb)
      return DXGI_ERROR_UNSUPPORTED;
   const std::lock_guard<std::mutex> lock(device->mutex);
   if (FAILED(device->submit_status))
      return device->submit_status;
   ResidencyBatch batch;
   const HRESULT collected = batch.collect(*device, request->NumObjects, request->pObjects, false);
   if (FAILED(collected) || batch.handles.empty())
      return collected;
   D3DDDI_MAKERESIDENT packet{};
   packet.NumAllocations = static_cast<UINT>(batch.handles.size());
   packet.AllocationList = batch.handles.data();
   packet.Flags = request->Flags;
   const HRESULT status = device->page_in_cb({device->domain.runtime_device}, request->pRTPagingQueue[0], &packet);
   const bool pending = status == E_PENDING;
   if (FAILED(status) && !pending)
      return status;
   if ((status != S_OK && !pending) || packet.NumAllocations != batch.handles.size() ||
       (pending && !packet.PagingFenceValue))
      return device->submit_status = DXGI_ERROR_DRIVER_INTERNAL_ERROR;
   batch.set_resident(true);
   if (pending) {
      request->WaitMask = 1;
      request->pPagingFenceValue[0] = packet.PagingFenceValue;
   }
   return status;
}

inline HRESULT APIENTRY evict_heaps(D3D12DDI_HDEVICE handle, const D3D12DDIARG_EVICT *request)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !request || request->Flags.Value)
      return E_INVALIDARG;
   if (!device->evict_cb)
      return DXGI_ERROR_UNSUPPORTED;
   const std::lock_guard<std::mutex> lock(device->mutex);
   if (device->submitted_work_pending)
      return DXGI_ERROR_WAS_STILL_DRAWING;
   ResidencyBatch batch;
   const HRESULT collected = batch.collect(*device, request->NumObjects, request->pObjects, true);
   if (FAILED(collected) || batch.handles.empty())
      return collected;
   D3DDDICB_EVICT packet{};
   packet.NumAllocations = static_cast<UINT>(batch.handles.size());
   packet.AllocationList = batch.handles.data();
   const HRESULT status = device->evict_cb({device->domain.runtime_device}, &packet);
   if (status == S_OK)
      batch.set_resident(false);
   else if (SUCCEEDED(status))
      return device->submit_status = DXGI_ERROR_DRIVER_INTERNAL_ERROR;
   return status;
}

}
