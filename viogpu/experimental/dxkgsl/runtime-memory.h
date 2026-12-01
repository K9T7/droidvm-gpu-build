/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-context.h"

#include <map>
#include <mutex>
#include <new>

namespace droidvm::adreno {

constexpr uint64_t native_page = 4096;
constexpr uint64_t heap_alignment = 65536;

struct Allocation {
   uint64_t address;
   uint64_t bytes;
   HANDLE runtime_resource;
   D3DKMT_HANDLE handle = 0;
   bool associated = false;
   bool resident = false;
   bool locked = false;
   void *map = nullptr;
   uint32_t maps = 0;
   uint64_t uav_bytes = 0;
   uint64_t buffer_bytes = 0;
};

struct RenderTargetHeap;
struct BufferDescriptorHeap;
struct Heap;
struct Resource;

struct Device {
   explicit Device(const RuntimeContext &context, const D3DDDI_DEVICECALLBACKS &callbacks,
                   const D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 &user,
                   const VIOGPU_WDDM_ADAPTER_INFO &info)
      : domain(context), kernel(callbacks), report_error(user.pfnSetErrorCb),
        report_list_error(user.pfnSetCommandListErrorCb), page_in_cb(user.pfnMakeResidentCb),
        evict_cb(user.pfnEvictCb), gpu_id(info.GpuId), chip_id(info.ChipId),
        gmem_bytes(info.GmemSize) {}

   RuntimeContext domain;
   D3DDDI_DEVICECALLBACKS kernel;
   PFND3D12DDI_SETERROR_CB report_error;
   PFND3D12DDI_SETCOMMANDLISTERROR_CB report_list_error;
   PFND3D12DDI_MAKERESIDENT_CB page_in_cb;
   PFND3D12DDI_EVICT_CB evict_cb;
   uint32_t gpu_id;
   uint64_t chip_id;
   uint32_t gmem_bytes;
   std::mutex mutex;
   std::map<uint64_t, Allocation> allocations;
   RenderTargetHeap *render_target_heaps = nullptr;
   BufferDescriptorHeap *buffer_descriptor_heaps = nullptr;
   Heap *heaps = nullptr;
   Resource *resources = nullptr;
   D3DDDICB_CREATEPAGINGQUEUE paging{};
   uint64_t paging_fence = 0;
   uint32_t submitted = 0;
   HRESULT submit_status = S_OK;
   bool submitted_work_pending = false;
};

inline HRESULT close_domain(Device &device)
{
   auto &domain = device.domain;
   if (!domain.buffers.hContext)
      return S_OK;
   D3DDDICB_DESTROYCONTEXT request{domain.buffers.hContext};
   const HRESULT status = device.kernel.pfnDestroyContextCb(domain.runtime_device, &request);
   if (SUCCEEDED(status)) {
      domain.buffers = {};
      domain.native = {};
   }
   return status;
}

inline HRESULT open_domain(Device &device)
{
   auto &domain = device.domain;
   if (domain.native.ContextId)
      return S_OK;
   HRESULT status = close_domain(device);
   if (FAILED(status))
      return status;
   VIOGPU_WDDM_CONTEXT_CREATE data{};
   data.Header = {VIOGPU_WDDM_ABI_MAGIC, VIOGPU_WDDM_ABI_VERSION, sizeof(data), 0};
   data.ExpectedResetGeneration = domain.generation;
   auto &request = domain.buffers;
   request = {};
   request.EngineAffinity = 1;
   request.pPrivateDriverData = &data;
   request.PrivateDriverDataSize = sizeof(data);
   status = device.kernel.pfnCreateContextCb(domain.runtime_device, &request);
   request.pPrivateDriverData = nullptr;
   request.PrivateDriverDataSize = 0;
   if (SUCCEEDED(status))
      status = query_runtime_context(domain);
   if (FAILED(status))
      close_domain(device);
   return status;
}

inline HRESULT wait_paging(Device &device)
{
   if (!device.paging_fence)
      return S_OK;
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait{};
   wait.ObjectCount = 1;
   wait.ObjectHandleArray = &device.paging.hSyncObject;
   wait.FenceValueArray = &device.paging_fence;
   const HRESULT result = device.kernel.pfnWaitForSynchronizationObjectFromCpuCb(
      device.domain.runtime_device, &wait);
   if (result == S_OK)
      device.paging_fence = 0;
   return result == S_OK ? S_OK : FAILED(result) ? result : E_FAIL;
}

inline HRESULT make_resident(Device &device, Allocation &allocation)
{
   if (!device.paging.hSyncObject) {
      if (device.paging.hPagingQueue)
         return E_FAIL;
      device.paging.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
      const HRESULT status = device.kernel.pfnCreatePagingQueueCb(device.domain.runtime_device, &device.paging);
      if (FAILED(status))
         return status;
      if (!device.paging.hPagingQueue || !device.paging.hSyncObject)
         return E_FAIL;
   }
   D3DDDI_MAKERESIDENT request{};
   request.hPagingQueue = device.paging.hPagingQueue;
   request.NumAllocations = 1;
   request.AllocationList = &allocation.handle;
   const HRESULT status = device.kernel.pfnMakeResidentCb(device.domain.runtime_device, &request);
   constexpr HRESULT status_pending = 0x103;
   if (status != S_OK && status != E_PENDING && status != status_pending)
      return FAILED(status) ? status : E_FAIL;
   allocation.resident = request.NumAllocations == 1;
   if (!allocation.resident)
      return E_FAIL;
   if (status != S_OK || request.PagingFenceValue) {
      if (!request.PagingFenceValue)
         return E_FAIL;
      device.paging_fence = request.PagingFenceValue;
      return wait_paging(device);
   }
   return S_OK;
}

inline HRESULT free_allocation(Device &device, Allocation &allocation)
{
   if (device.submitted_work_pending)
      return DXGI_ERROR_WAS_STILL_DRAWING;
   const HANDLE runtime = device.domain.runtime_device;
   if (allocation.locked) {
      D3DDDICB_UNLOCK2 unlock{allocation.handle};
      const HRESULT status = device.kernel.pfnUnlock2Cb(runtime, &unlock);
      if (FAILED(status))
         return status;
      allocation.map = nullptr;
      allocation.locked = false;
      allocation.maps = 0;
   }
   if (allocation.resident) {
      const HRESULT paged = wait_paging(device);
      if (FAILED(paged))
         return paged;
      D3DDDICB_EVICT evict{};
      evict.NumAllocations = 1;
      evict.AllocationList = &allocation.handle;
      const HRESULT status = device.kernel.pfnEvictCb(runtime, &evict);
      if (FAILED(status))
         return status;
      allocation.resident = false;
   }
   if (allocation.handle || allocation.associated) {
      D3DDDICB_DEALLOCATE destroy{};
      destroy.hResource = allocation.associated ? allocation.runtime_resource : nullptr;
      destroy.NumAllocations = allocation.handle ? 1 : 0;
      destroy.HandleList = allocation.handle ? &allocation.handle : nullptr;
      const HRESULT status = device.kernel.pfnDeallocateCb(runtime, &destroy);
      if (FAILED(status))
         return status;
   }
   device.allocations.erase(allocation.address);
   return S_OK;
}

inline HRESULT allocate(Device &device, uint64_t bytes, uint64_t alignment,
                        HANDLE runtime_resource, Allocation **output)
{
   HRESULT status = open_domain(device);
   if (FAILED(status))
      return status;
   status = wait_paging(device);
   if (FAILED(status))
      return status;
   const auto &domain = device.domain.native;
   uint64_t address = domain.VaStart;
   for (auto it = device.allocations.begin();; ++it) {
      if (address > UINT64_MAX - (alignment - 1))
         return E_OUTOFMEMORY;
      address = (address + alignment - 1) & ~(alignment - 1);
      const uint64_t limit = it == device.allocations.end() ? domain.VaStart + domain.VaSize : it->first;
      if (address <= limit && bytes <= limit - address)
         break;
      if (it == device.allocations.end())
         return E_OUTOFMEMORY;
      address = it->first + it->second.bytes;
   }
   Allocation *allocation;
   try {
      allocation = &device.allocations.emplace(address, Allocation{address, bytes, runtime_resource}).first->second;
   } catch (const std::bad_alloc &) {
      return E_OUTOFMEMORY;
   }
   VIOGPU_WDDM_ALLOCATION_INFO data{};
   data.Header = {VIOGPU_WDDM_ABI_MAGIC, VIOGPU_WDDM_ABI_VERSION, sizeof(data), 0};
   data.Size = bytes;
   data.Alignment = native_page;
   data.Flags = VIOGPU_WDDM_ALLOCATION_NATIVE | VIOGPU_WDDM_ALLOCATION_CPU_VISIBLE;
   data.RequestedIova = address;
   data.ContextId = domain.ContextId;
   data.ExpectedResetGeneration = domain.ResetGeneration;
   D3DDDI_ALLOCATIONINFO info{};
   info.pPrivateDriverData = &data;
   info.PrivateDriverDataSize = sizeof(data);
   D3DDDICB_ALLOCATE request{};
   request.hResource = runtime_resource;
   request.NumAllocations = 1;
   request.pAllocationInfo = &info;
   status = device.kernel.pfnAllocateCb(device.domain.runtime_device, &request);
   allocation->handle = info.hAllocation;
   allocation->associated = runtime_resource && (request.hKMResource || info.hAllocation);
   if (SUCCEEDED(status))
      status = allocation->handle ? make_resident(device, *allocation) : E_FAIL;
   if (FAILED(status)) {
      if (FAILED(free_allocation(device, *allocation)))
         allocation->associated = false;
      return status;
   }
   *output = allocation;
   return S_OK;
}

inline HRESULT lock_allocation(Device &device, Allocation &allocation, void **out)
{
   D3DDDICB_LOCK2 request{};
   request.hAllocation = allocation.handle;
   const HRESULT status = device.kernel.pfnLock2Cb(device.domain.runtime_device, &request);
   if (FAILED(status))
      return status;
   allocation.locked = true;
   if (!request.pData) {
      D3DDDICB_UNLOCK2 unlock{allocation.handle};
      if (SUCCEEDED(device.kernel.pfnUnlock2Cb(device.domain.runtime_device, &unlock)))
         allocation.locked = false;
      return E_FAIL;
   }
   allocation.map = request.pData;
   *out = request.pData;
   return S_OK;
}

inline HRESULT unlock_allocation(Device &device, Allocation &allocation)
{
   D3DDDICB_UNLOCK2 request{allocation.handle};
   const HRESULT status = device.kernel.pfnUnlock2Cb(device.domain.runtime_device, &request);
   if (SUCCEEDED(status)) {
      allocation.map = nullptr;
      allocation.locked = false;
   }
   return status;
}

}
