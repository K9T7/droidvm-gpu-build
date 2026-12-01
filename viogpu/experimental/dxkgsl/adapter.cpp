/* SPDX-License-Identifier: MIT */
#include "runtime-copy.h"
#include "runtime-resource-barriers.h"
#include "runtime-resource-layout.h"
#include "runtime-buffer-alias.h"
#include "runtime-residency.h"
#include "runtime-buffer-descriptors.h"
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
#include "runtime-compute.h"
#include "runtime-color.h"
#include "runtime-operations.h"
#endif

#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>

namespace droidvm::adreno {
namespace {

struct Adapter {
   HANDLE runtime;
   PFND3DDDI_QUERYADAPTERINFOCB query;
   VIOGPU_WDDM_ADAPTER_INFO info;
};

std::mutex adapters_lock;
std::unordered_map<void *, std::shared_ptr<const Adapter>> adapters;

std::shared_ptr<const Adapter> find_adapter(D3D12DDI_HADAPTER handle)
{
   const std::lock_guard<std::mutex> lock(adapters_lock);
   const auto found = adapters.find(handle.pDrvPrivate);
   return found == adapters.end() ? nullptr : found->second;
}

HRESULT query_adapter(Adapter &adapter)
{
   VIOGPU_WDDM_ADAPTER_INFO info{};
   D3DDDICB_QUERYADAPTERINFO request{&info, sizeof(info)};
   const HRESULT status = adapter.query(adapter.runtime, &request);
   if (FAILED(status))
      return status;
   if (request.pPrivateDriverData != &info || request.PrivateDriverDataSize != sizeof(info) ||
       !tu_wddm_validate_adapter_info(&info) || !info.HasCachedCoherentMemory)
      return DXGI_ERROR_UNSUPPORTED;
   adapter.info = info;
   return S_OK;
}

HRESULT APIENTRY versions(D3D12DDI_HADAPTER handle, UINT32 *count, UINT64 *)
{
   if (!count || !find_adapter(handle))
      return E_INVALIDARG;
   *count = 0;
   return S_OK;
}

HRESULT APIENTRY optional_tables(D3D12DDI_HADAPTER handle, UINT32 *count, D3D12DDI_TABLE_REQUEST *)
{
   if (!count || !find_adapter(handle))
      return E_INVALIDARG;
   *count = 0;
   return S_OK;
}

HRESULT APIENTRY get_caps(D3D12DDI_HADAPTER handle, const D3D12DDIARG_GETCAPS *request)
{
   const auto adapter = find_adapter(handle);
   if (!adapter || !request || !request->pData || !request->DataSize)
      return E_INVALIDARG;
   auto put = [request](const auto &value) {
      if (request->DataSize != sizeof(value))
         return E_INVALIDARG;
      std::memcpy(request->pData, &value, sizeof(value));
      return S_OK;
   };
   switch (request->Type) {
   case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE: {
      if (!request->pInfo || *static_cast<const UINT *>(request->pInfo) ||
          request->DataSize != sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS))
         return E_INVALIDARG;
      Adapter fresh = *adapter;
      const HRESULT status = query_adapter(fresh);
      if (FAILED(status))
         return status;
      if (fresh.info.ResetGeneration != adapter->info.ResetGeneration ||
          fresh.info.GpuId != adapter->info.GpuId || fresh.info.ChipId != adapter->info.ChipId)
         return DXGI_ERROR_DEVICE_REMOVED;
      return put(D3D12DDI_MEMORY_ARCHITECTURE_CAPS{TRUE, TRUE, TRUE});
   }
   case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT:
      return request->pInfo ? DXGI_ERROR_UNSUPPORTED : put(D3D12DDI_TEXTURE_LAYOUT_CAPS{});
   case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS: {
      if (!request->pInfo)
         return E_INVALIDARG;
      const auto *info = static_cast<const UINT *>(request->pInfo);
      if (info[0] != D3D12DDI_TL_ROW_MAJOR || info[1] > D3D12DDI_FUNCUNIT_COPY_DST)
         return DXGI_ERROR_UNSUPPORTED;
      D3D12DDI_ROW_MAJOR_LAYOUT_CAPS caps{};
      for (auto &sub : caps.SubCaps)
         sub = {4, 512, 256, 256};
      return put(caps);
   }
   default:
      return DXGI_ERROR_UNSUPPORTED;
   }
}

HRESULT APIENTRY close_adapter(D3D12DDI_HADAPTER handle)
{
   const std::lock_guard<std::mutex> lock(adapters_lock);
   return adapters.erase(handle.pDrvPrivate) ? S_OK : E_INVALIDARG;
}

bool supported_context_abi(UINT interface_version, UINT version, D3D12DDI_CREATE_DEVICE_FLAGS flags)
{
   return interface_version == D3D12DDI_INTERFACE_VERSION_R0 && (version >> 16) >= D3D12DDI_BUILD_VERSION &&
      !(flags & ~D3D12DDI_CREATE_DEVICE_FLAG_DISABLE_IMPLICIT_MGPU);
}

SIZE_T APIENTRY device_size(D3D12DDI_HADAPTER handle, const D3D12DDIARG_CALCPRIVATEDEVICESIZE *request)
{
   if (!request || !supported_context_abi(request->Interface, request->Version, request->Flags))
      return 0;
   return find_adapter(handle) ? sizeof(Device) : 0;
}

HRESULT APIENTRY create_device(D3D12DDI_HADAPTER handle, const D3D12DDIARG_CREATEDEVICE_0003 *request)
{
   const auto adapter = find_adapter(handle);
   if (!adapter || !request || !request->hDrvDevice.pDrvPrivate || !request->pKTCallbacks ||
       !request->p12UMCallbacks || !request->p12UMCallbacks->pfnSetErrorCb ||
       !request->p12UMCallbacks->pfnSetCommandListErrorCb)
      return E_INVALIDARG;
   if (!supported_context_abi(request->Interface, request->Version, request->Flags))
      return DXGI_ERROR_UNSUPPORTED;
   Adapter fresh = *adapter;
   const HRESULT status = query_adapter(fresh);
   if (FAILED(status))
      return status;
   if (fresh.info.ResetGeneration != adapter->info.ResetGeneration ||
       fresh.info.GpuId != adapter->info.GpuId || fresh.info.ChipId != adapter->info.ChipId)
      return DXGI_ERROR_DEVICE_REMOVED;

   const auto *callbacks = request->p12UMCallbacks;
   const RuntimeContext context{
      adapter->runtime, request->hRTDevice.handle, {}, callbacks->pfnCreateContextCb,
      callbacks->pfnDestroyContextCb, request->pKTCallbacks->pfnEscapeCb,
      fresh.info.ResetGeneration};
   const auto &kernel = *request->pKTCallbacks;
   if (!context.runtime_device || !context.create || !context.destroy || !context.escape ||
       !kernel.pfnCreateContextCb || !kernel.pfnDestroyContextCb || !kernel.pfnAllocateCb ||
       !kernel.pfnDeallocateCb || !kernel.pfnLock2Cb || !kernel.pfnUnlock2Cb || !kernel.pfnRenderCb ||
       !kernel.pfnCreatePagingQueueCb || !kernel.pfnDestroyPagingQueueCb || !kernel.pfnMakeResidentCb ||
       !kernel.pfnEvictCb || !kernel.pfnWaitForSynchronizationObjectFromCpuCb)
      return DXGI_ERROR_UNSUPPORTED;
   new (request->hDrvDevice.pDrvPrivate) Device(context, kernel, *callbacks, fresh.info);
   return S_OK;
}

bool supported_queue_flags(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   if (flags == D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE || flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D)
      return true;
#endif
   return flags == D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
}

bool supported_queue(const D3D12DDIARG_CREATECOMMANDQUEUE_0001 &request)
{
   return request.NodeMask <= 1 && supported_queue_flags(request.QueueFlags);
}

SIZE_T APIENTRY queue_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATECOMMANDQUEUE_0001 *request)
{
   return handle.pDrvPrivate && request && supported_queue(*request) ? sizeof(RuntimeQueue) : 0;
}

HRESULT APIENTRY create_queue(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATECOMMANDQUEUE_0001 *request)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !request || !request->hDrvCommandQueue.pDrvPrivate || !request->hRTCommandQueue.handle)
      return E_INVALIDARG;
   if (!supported_queue(*request))
      return DXGI_ERROR_UNSUPPORTED;

   const std::lock_guard<std::mutex> lock(device->mutex);
   HRESULT status = open_domain(*device);
   if (FAILED(status))
      return status;
   RuntimeContext context = device->domain;
   context.buffers = {};
   context.native = {};
   context.runtime_queue = request->hRTCommandQueue;
   status = open_runtime_context(context, device->domain.native.ContextId);
   if (FAILED(status)) {
      const HRESULT rollback = close_runtime_context(context);
      if (FAILED(rollback))
         device->report_error({context.runtime_device}, rollback);
      return status;
   }
   new (request->hDrvCommandQueue.pDrvPrivate) RuntimeQueue{device, context, request->QueueFlags};
   return S_OK;
}

void APIENTRY destroy_queue(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDQUEUE queue)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !queue.pDrvPrivate)
      return;
   auto *owned = static_cast<RuntimeQueue *>(queue.pDrvPrivate);
   HRESULT status;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      status = retire(*owned);
      const HRESULT closed = close_runtime_context(owned->context);
      if (owned->pending && SUCCEEDED(closed))
         device->submitted_work_pending = false;
      if (SUCCEEDED(closed)) {
         for (auto *allocation : {owned->command, owned->compute_program, owned->compute_completion,
                                  owned->graphics_program}) {
            if (allocation) {
               const HRESULT freed = free_allocation(*device, *allocation);
               if (SUCCEEDED(status))
                  status = freed;
            }
         }
      }
      if (SUCCEEDED(status))
         status = closed;
      if (owned->pending && FAILED(closed))
         device->submit_status = status;
   }
   if (owned->retirement_event)
      CloseHandle(owned->retirement_event);
   owned->~RuntimeQueue();
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

bool valid_buffer(const D3D12DDIARG_CREATERESOURCE_0003 &resource)
{
   auto supported_flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   supported_flags |= D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
#endif
   return resource.ResourceType == D3D12DDI_RT_BUFFER && resource.Width &&
      resource.Width <= (UINT32_MAX & ~(heap_alignment - 1)) &&
      resource.Height == 1 && resource.DepthOrArraySize == 1 && resource.MipLevels == 1 &&
      resource.Format == DXGI_FORMAT_UNKNOWN && resource.SampleDesc.Count == 1 && !resource.SampleDesc.Quality &&
      resource.Layout == D3D12DDI_TL_ROW_MAJOR && !resource.pRowMajorLayout &&
      !(resource.Flags & ~supported_flags) &&
      !resource.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate && !resource.ReuseBufferGPUVA.BaseAddress.UMD.Offset;
}

uint32_t image_pitch(const D3D12DDIARG_CREATERESOURCE_0003 &resource)
{
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   return color_pitch(resource);
#else
   return 0;
#endif
}

uint64_t resource_bytes(const D3D12DDIARG_CREATERESOURCE_0003 &resource, uint32_t pitch)
{
   return pitch ? uint64_t(pitch) * resource.Height : valid_buffer(resource) ? resource.Width : 0;
}

bool valid_independent_heap(const D3D12DDIARG_CREATEHEAP_0001 &heap)
{
   return heap.ByteSize && heap.ByteSize <= (UINT32_MAX & ~(heap_alignment - 1)) &&
      !(heap.ByteSize % heap_alignment) && supported_committed_alignment(heap.Alignment) &&
      heap.Flags == D3D12DDI_HEAP_FLAG_BUFFERS && heap.CreationNodeMask <= 1 && heap.VisibleNodeMask <= 1 &&
      heap.MemoryPool == D3D12DDI_MEMORY_POOL_L0 &&
      heap.CPUPageProperty >= D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
      heap.CPUPageProperty <= D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
}

bool valid_alias_description(const D3D12DDIARG_CREATERESOURCE_0003 &resource)
{
#ifndef DROIDVM_EXPERIMENTAL_COMPUTE
   auto logical = resource;
   logical.ReuseBufferGPUVA = {};
   return resource.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate && valid_buffer(logical);
#else
   // Root UAV and index paths currently keep one range per Allocation. Do not
   // admit ambiguous logical extents into those profiles until that changes.
   (void)resource;
   return false;
#endif
}

HRESULT create_buffer_alias(Device &device, D3D12DDI_HHEAP heap,
                            const D3D12DDIARG_CREATERESOURCE_0003 *request,
                            const D3D12DDI_CLEAR_VALUES *clear, D3D12DDI_HRESOURCE output)
{
   if (!request || heap.pDrvPrivate || clear || !output.pDrvPrivate)
      return E_INVALIDARG;
   if (!valid_alias_description(*request))
      return DXGI_ERROR_UNSUPPORTED;
   const auto desc = *request;
   const std::lock_guard<std::mutex> lock(device.mutex);
   const auto &placement = desc.ReuseBufferGPUVA.BaseAddress.UMD;
   const auto *parent = find_resource(device, placement.hResource.pDrvPrivate);
   uint64_t offset = 0;
   if (!parent || !alias_resource_slot_free(device, output.pDrvPrivate) ||
       FAILED(buffer_alias_span(*parent, placement.Offset, desc.Width, offset)))
      return E_INVALIDARG;
   auto *child = new (output.pDrvPrivate) Resource{
      parent->heap, desc.Width, static_cast<uint32_t>(desc.Width), 1, 0, DXGI_FORMAT_UNKNOWN,
      parent->storage, offset, true};
   register_resource(device, *child);
   return S_OK;
}

D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY heap_size(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATEHEAP_0001 *heap, const D3D12DDIARG_CREATERESOURCE_0003 *resource)
{
   if (handle.pDrvPrivate && !heap && resource)
      return valid_alias_description(*resource) ? D3D12DDI_HEAP_AND_RESOURCE_SIZES{0, sizeof(Resource)}
                                                : D3D12DDI_HEAP_AND_RESOURCE_SIZES{};
   if (handle.pDrvPrivate && heap && !resource)
      return valid_independent_heap(*heap) ? D3D12DDI_HEAP_AND_RESOURCE_SIZES{sizeof(Heap), 0}
                                           : D3D12DDI_HEAP_AND_RESOURCE_SIZES{};
   return handle.pDrvPrivate && heap && resource && supported_committed_alignment(heap->Alignment) &&
      resource_bytes(*resource, image_pitch(*resource))
      ? D3D12DDI_HEAP_AND_RESOURCE_SIZES{sizeof(Heap), sizeof(Resource)}
      : D3D12DDI_HEAP_AND_RESOURCE_SIZES{};
}

void APIENTRY allocation_info(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATERESOURCE_0003 *resource,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS, UINT64 alignment, UINT node_mask, D3D12DDI_RESOURCE_ALLOCATION_INFO *out)
{
   if (!out)
      return;
   *out = {};
   if (!handle.pDrvPrivate || !resource || node_mask > 1 || !supported_committed_alignment(alignment))
      return;
   auto logical = *resource;
   if (logical.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate) {
      if (!valid_alias_description(logical))
         return;
      logical.ReuseBufferGPUVA = {};
   }
   const uint32_t pitch = image_pitch(logical);
   const uint64_t size = resource_bytes(logical, pitch);
   if (!size)
      return;
   *out = committed_resource_allocation_info(size, pitch != 0);
}

HRESULT APIENTRY create_heap(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATEHEAP_0001 *desc,
   D3D12DDI_HHEAP heap_handle, D3D12DDI_HRTRESOURCE runtime_resource,
   const D3D12DDIARG_CREATERESOURCE_0003 *resource, const D3D12DDI_CLEAR_VALUES *clear,
   D3D12DDI_HRESOURCE resource_handle)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return E_INVALIDARG;
   if (!desc)
      return create_buffer_alias(*device, heap_handle, resource, clear, resource_handle);
   if (!heap_handle.pDrvPrivate)
      return E_INVALIDARG;
   if (!resource) {
      if (resource_handle.pDrvPrivate || runtime_resource.handle || clear)
         return E_INVALIDARG;
      if (!valid_independent_heap(*desc))
         return DXGI_ERROR_UNSUPPORTED;
      const std::lock_guard<std::mutex> lock(device->mutex);
      if (find_heap(*device, heap_handle.pDrvPrivate))
         return E_INVALIDARG;
      std::shared_ptr<HeapStorage> storage;
      try { storage = std::make_shared<HeapStorage>(HeapStorage{
         device, nullptr, desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE}); }
      catch (const std::bad_alloc &) { return E_OUTOFMEMORY; }
      Allocation *allocation = nullptr;
      const HRESULT status = allocate(*device, desc->ByteSize, heap_alignment, nullptr, &allocation);
      if (FAILED(status))
         return status;
      storage->allocation = allocation;
      auto *heap = new (heap_handle.pDrvPrivate) Heap{
         device, allocation, storage->cpu_visible, nullptr, device->heaps, storage};
      device->heaps = heap;
      return S_OK;
   }
   if (!resource_handle.pDrvPrivate || !runtime_resource.handle)
      return E_INVALIDARG;
   const uint32_t pitch = image_pitch(*resource);
   const uint64_t size = resource_bytes(*resource, pitch);
   const auto flags = pitch ? D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES : D3D12DDI_HEAP_FLAG_BUFFERS;
   if (!size || (clear && (!pitch || clear->Format != resource->Format)) || desc->Flags != flags ||
       (pitch && desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) ||
       desc->CreationNodeMask > 1 || desc->VisibleNodeMask > 1 || desc->MemoryPool != D3D12DDI_MEMORY_POOL_L0 ||
       !supported_committed_alignment(desc->Alignment) ||
       desc->CPUPageProperty > D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK)
      return DXGI_ERROR_UNSUPPORTED;
   const uint64_t rounded = committed_resource_allocation_info(size, pitch != 0).ResourceDataSize;
   // UINT64_MAX asks the driver to size the committed heap from its resource.
   const uint64_t bytes = !desc->ByteSize || desc->ByteSize == UINT64_MAX ? rounded : desc->ByteSize;
   if (bytes < rounded || bytes > (UINT32_MAX & ~(heap_alignment - 1)) || bytes % heap_alignment)
      return E_INVALIDARG;
   const std::lock_guard<std::mutex> lock(device->mutex);
   if (find_heap(*device, heap_handle.pDrvPrivate) || find_resource(*device, resource_handle.pDrvPrivate))
      return E_INVALIDARG;
   std::shared_ptr<HeapStorage> storage;
   try { storage = std::make_shared<HeapStorage>(HeapStorage{
      device, nullptr, desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE}); }
   catch (const std::bad_alloc &) { return E_OUTOFMEMORY; }
   Allocation *allocation = nullptr;
   const HRESULT status = allocate(*device, bytes, heap_alignment, runtime_resource.handle, &allocation);
   if (FAILED(status))
      return status;
   if (resource->Flags & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)
      allocation->uav_bytes = resource->Width;
   if (!pitch)
      allocation->buffer_bytes = size;
   storage->allocation = allocation;
   auto *heap = new (heap_handle.pDrvPrivate)
      Heap{device, allocation, storage->cpu_visible,
           static_cast<Resource *>(resource_handle.pDrvPrivate), device->heaps, storage};
   auto *created = new (resource_handle.pDrvPrivate) Resource{storage.get(), size,
      static_cast<uint32_t>(resource->Width), resource->Height, pitch, resource->Format, storage};
   register_resource(*device, *created);
   device->heaps = heap;
   return S_OK;
}

void APIENTRY destroy_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HHEAP heap_handle, D3D12DDI_HRESOURCE resource)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      auto *heap = find_heap(*device, heap_handle.pDrvPrivate);
      auto *res = find_resource(*device, resource.pDrvPrivate);
      if (!heap_handle.pDrvPrivate && res && res->captured) {
         auto storage = res->storage;
         unregister_resource(*device, *res);
         res->~Resource();
         status = release_heap_storage(storage);
      } else if (heap && heap->resource == resource.pDrvPrivate &&
                 (!heap->resource || (res && res->heap == heap->storage.get()))) {
         auto storage = heap->storage;
         for (auto **slot = &device->heaps; *slot; slot = &(*slot)->next)
            if (*slot == heap) { *slot = heap->next; break; }
         if (res) {
            unregister_resource(*device, *res);
            res->~Resource();
         }
         heap->~Heap();
         status = release_heap_storage(storage);
      }
   }
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

HRESULT APIENTRY map_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HHEAP heap_handle, void **out)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (out)
      *out = nullptr;
   if (!device || !out)
      return E_INVALIDARG;
   const std::lock_guard<std::mutex> lock(device->mutex);
   auto *heap = find_heap(*device, heap_handle.pDrvPrivate);
   if (!heap)
      return E_INVALIDARG;
   if (!heap->cpu_visible)
      return DXGI_ERROR_INVALID_CALL;
   auto &allocation = *heap->allocation;
   if (!allocation.resident)
      return DXGI_ERROR_INVALID_CALL;
   if (allocation.maps == UINT32_MAX)
      return E_OUTOFMEMORY;
   if (!allocation.locked) {
      const HRESULT status = lock_allocation(*device, allocation, out);
      if (FAILED(status))
         return status;
   }
   if (!allocation.map)
      return E_FAIL;
   ++allocation.maps;
   *out = allocation.map;
   return S_OK;
}

void APIENTRY unmap_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HHEAP heap_handle)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      auto *heap = find_heap(*device, heap_handle.pDrvPrivate);
      if (heap) {
         status = S_OK;
         auto &allocation = *heap->allocation;
         if (allocation.maps && !--allocation.maps)
            status = unlock_allocation(*device, allocation);
      }
   }
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

bool supported_list(D3D12DDI_COMMAND_LIST_TYPE type, D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   return type == D3D12DDI_COMMAND_LIST_TYPE_DIRECT && supported_queue_flags(flags);
}

SIZE_T APIENTRY allocator_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATECOMMANDALLOCATOR *req)
{
   return handle.pDrvPrivate && req && supported_list(req->Type, req->QueueFlags) ? sizeof(Allocator) : 0;
}

HRESULT APIENTRY create_allocator(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATECOMMANDALLOCATOR *req)
{
   if (!allocator_size(handle, req) || !req->hDrvCommandAllocator.pDrvPrivate)
      return E_INVALIDARG;
   try {
      new (req->hDrvCommandAllocator.pDrvPrivate) Allocator{
         static_cast<Device *>(handle.pDrvPrivate), req->QueueFlags, std::make_shared<AllocatorRecording>()};
   } catch (const std::bad_alloc &) {
      return E_OUTOFMEMORY;
   }
   return S_OK;
}

void APIENTRY reset_allocator(D3D12DDI_HCOMMANDALLOCATOR handle)
{
   auto *allocator = static_cast<Allocator *>(handle.pDrvPrivate);
   if (!allocator)
      return;
   auto &device = *allocator->device;
   {
      const std::lock_guard<std::mutex> lock(device.mutex);
      auto &recording = *allocator->recording;
      // Successful ExecuteCommandLists retires before releasing this mutex.
      if (!recording.active && !device.submitted_work_pending && recording.generation != UINT64_MAX) {
         ++recording.generation;
         return;
      }
   }
   device.report_error({device.domain.runtime_device}, DXGI_ERROR_INVALID_CALL);
}

void APIENTRY destroy_allocator(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDALLOCATOR allocator_handle)
{
   auto *allocator = static_cast<Allocator *>(allocator_handle.pDrvPrivate);
   if (!allocator || allocator->device != handle.pDrvPrivate)
      return;
   const std::lock_guard<std::mutex> lock(allocator->device->mutex);
   allocator->recording->alive = false;
   allocator->~Allocator();
}

SIZE_T APIENTRY list_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_LIST_0001 *req)
{
   return handle.pDrvPrivate && req && supported_list(req->Type, req->QueueFlags) &&
      !req->CommandListFlags && req->NodeMask <= 1 ? sizeof(RuntimeList) : 0;
}

HRESULT APIENTRY create_list(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_LIST_0001 *req)
{
   if (!list_size(handle, req) || !req->hDrvCommandList.pDrvPrivate || !req->hRTCommandList.handle ||
       !req->hDrvCommandAllocator.pDrvPrivate)
      return E_INVALIDARG;
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   auto *allocator = static_cast<Allocator *>(req->hDrvCommandAllocator.pDrvPrivate);
   if (allocator->device != device || allocator->flags != req->QueueFlags)
      return E_INVALIDARG;
   const std::lock_guard<std::mutex> lock(device->mutex);
   auto &recording = *allocator->recording;
   if (recording.active)
      return DXGI_ERROR_INVALID_CALL;
   recording.active = new (req->hDrvCommandList.pDrvPrivate) RuntimeList{
      device, req->hRTCommandList, req->QueueFlags, allocator->recording, recording.generation, {}, {}};
   return S_OK;
}

D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY resource_address(D3D12DDI_HDEVICE handle, D3D12DDI_HRESOURCE resource)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return 0;
   const std::lock_guard<std::mutex> lock(device->mutex);
   const auto *buffer = find_resource(*device, resource.pDrvPrivate);
   return buffer && !buffer->pitch ? buffer->heap->allocation->address + buffer->offset : 0;
}

D3DKMT_HANDLE APIENTRY resource_allocation_handle(D3D12DDI_HDEVICE handle, D3D10DDI_HRESOURCE resource)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return 0;
   const std::lock_guard<std::mutex> lock(device->mutex);
   const auto *res = find_resource(*device, resource.pDrvPrivate);
   return res ? res->heap->allocation->handle : 0;
}

UINT APIENTRY physical_adapter_mask(D3D12DDI_HDEVICE handle)
{
   return handle.pDrvPrivate ? 1 : 0;
}

void APIENTRY query_node_map(D3D12DDI_HDEVICE handle, UINT count, UINT *nodes)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   if (count != 1 || !nodes) {
      device->report_error({device->domain.runtime_device}, E_INVALIDARG);
      return;
   }
   nodes[0] = 0;
}

void APIENTRY destroy_list(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDLIST list_handle)
{
   auto *list = static_cast<RuntimeList *>(list_handle.pDrvPrivate);
   if (!list || list->device != handle.pDrvPrivate)
      return;
   const std::lock_guard<std::mutex> lock(list->device->mutex);
   if (list->recording->active == list)
      list->recording->active = nullptr;
   list->~RuntimeList();
}

SIZE_T APIENTRY fence_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_FENCE *)
{
   return handle.pDrvPrivate ? sizeof(Fence) : 0;
}

HRESULT APIENTRY create_fence(D3D12DDI_HDEVICE handle, D3D12DDI_HFENCE fence,
                               const D3D12DDIARG_CREATE_FENCE *request)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !fence.pDrvPrivate || !request || !request->Fences || !request->FenceCount)
      return E_INVALIDARG;
   if (request->FenceCount != 1 || (request->Fences[0].Flags & ~D3D12DDI_FENCE_FLAG_BOTTOM_OF_PIPE))
      return DXGI_ERROR_UNSUPPORTED;
   new (fence.pDrvPrivate) Fence{device};
   return S_OK;
}

void APIENTRY destroy_fence(D3D12DDI_HDEVICE, D3D12DDI_HFENCE handle)
{
   if (handle.pDrvPrivate)
      static_cast<Fence *>(handle.pDrvPrivate)->~Fence();
}

void APIENTRY destroy_device(D3D12DDI_HDEVICE handle)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   for (auto entry = device->allocations.begin(); entry != device->allocations.end();) {
      const HRESULT status = free_allocation(*device, (entry++)->second);
      if (FAILED(status))
         device->report_error({device->domain.runtime_device}, status);
   }
   if (device->paging.hPagingQueue) {
      D3DDDI_DESTROYPAGINGQUEUE request{device->paging.hPagingQueue};
      const HRESULT status = device->kernel.pfnDestroyPagingQueueCb(device->domain.runtime_device, &request);
      if (FAILED(status))
         device->report_error({device->domain.runtime_device}, status);
   }
   const HRESULT status = close_domain(*device);
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
   device->~Device();
}

HRESULT APIENTRY fill_table(D3D12DDI_HADAPTER handle, D3D12DDI_TABLE_TYPE type, void *output,
                            SIZE_T bytes, UINT index, D3D12DDI_HRTTABLE)
{
   if (!find_adapter(handle) || !output || index)
      return E_INVALIDARG;
   switch (type) {
   case D3D12DDI_TABLE_TYPE_DEVICE_CORE: {
      if (bytes != sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0003))
         return E_INVALIDARG;
      auto &table = *static_cast<D3D12DDI_DEVICE_FUNCS_CORE_0003 *>(output);
      table = {};
      table.pfnCalcPrivateCommandQueueSize = queue_size;
      table.pfnCreateCommandQueue = create_queue;
      table.pfnDestroyCommandQueue = destroy_queue;
      table.pfnCalcPrivateCommandAllocatorSize = allocator_size;
      table.pfnCreateCommandAllocator = create_allocator;
      table.pfnDestroyCommandAllocator = destroy_allocator;
      table.pfnResetCommandAllocator = reset_allocator;
      table.pfnCalcPrivateCommandListSize = list_size;
      table.pfnCreateCommandList = create_list;
      table.pfnDestroyCommandList = destroy_list;
      table.pfnCalcPrivateHeapAndResourceSizes = heap_size;
      table.pfnCheckResourceAllocationInfo = allocation_info;
      table.pfnCheckExistingResourceAllocationInfo = existing_resource_allocation_info;
      table.pfnCheckSubresourceInfo = resource_subresource_info;
      table.pfnCreateHeapAndResource = create_heap;
      table.pfnDestroyHeapAndResource = destroy_heap;
      table.pfnMapHeap = map_heap;
      table.pfnUnmapHeap = unmap_heap;
      table.pfnMakeResident = page_in_heaps;
      table.pfnEvict = evict_heaps;
      table.pfnCalcPrivateFenceSize = fence_size;
      table.pfnCreateFence = create_fence;
      table.pfnDestroyFence = destroy_fence;
      table.pfnCheckResourceVirtualAddress = resource_address;
      table.pfnCheckResourceAllocationHandle = resource_allocation_handle;
      table.pfnGetImplicitPhysicalAdapterMask = physical_adapter_mask;
      table.pfnQueryNodeMap = query_node_map;
      table.pfnCalcPrivateDescriptorHeapSize = descriptor_heap_size;
      table.pfnCreateDescriptorHeap = create_descriptor_heap;
      table.pfnDestroyDescriptorHeap = destroy_descriptor_heap;
      table.pfnGetDescriptorSizeInBytes = descriptor_stride;
      table.pfnGetCPUDescriptorHandleForHeapStart = cpu_descriptor_start;
      table.pfnGetGPUDescriptorHandleForHeapStart = gpu_descriptor_start;
      table.pfnCreateConstantBufferView = create_cbv;
      table.pfnCreateUnorderedAccessView = create_buffer_uav;
      table.pfnCopyDescriptors = copy_descriptors;
      table.pfnCopyDescriptorsSimple = copy_descriptors_simple;
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
      table.pfnCheckFormatSupport = color_format_support;
      table.pfnCheckMultisampleQualityLevels = color_sample_levels;
      table.pfnCalcPrivateBlendStateSize = graphics_state_size<D3D12DDI_BLEND_DESC>;
      table.pfnCreateBlendState = create_graphics_state<D3D12DDI_BLEND_DESC, D3D12DDI_HBLENDSTATE>;
      table.pfnDestroyBlendState = destroy_graphics_state<D3D12DDI_BLEND_DESC, D3D12DDI_HBLENDSTATE>;
      table.pfnCalcPrivateDepthStencilStateSize = graphics_state_size<D3D12DDI_DEPTH_STENCIL_DESC>;
      table.pfnCreateDepthStencilState = create_graphics_state<D3D12DDI_DEPTH_STENCIL_DESC, D3D12DDI_HDEPTHSTENCILSTATE>;
      table.pfnDestroyDepthStencilState = destroy_graphics_state<D3D12DDI_DEPTH_STENCIL_DESC, D3D12DDI_HDEPTHSTENCILSTATE>;
      table.pfnCalcPrivateRasterizerStateSize = graphics_state_size<D3D12DDI_RASTERIZER_DESC>;
      table.pfnCreateRasterizerState = create_graphics_state<D3D12DDI_RASTERIZER_DESC, D3D12DDI_HRASTERIZERSTATE>;
      table.pfnDestroyRasterizerState = destroy_graphics_state<D3D12DDI_RASTERIZER_DESC, D3D12DDI_HRASTERIZERSTATE>;
      table.pfnCalcPrivateElementLayoutSize = graphics_state_size<D3D12DDIARG_CREATEELEMENTLAYOUT>;
      table.pfnCreateElementLayout = create_graphics_state<D3D12DDIARG_CREATEELEMENTLAYOUT, D3D12DDI_HELEMENTLAYOUT>;
      table.pfnDestroyElementLayout = destroy_graphics_state<D3D12DDIARG_CREATEELEMENTLAYOUT, D3D12DDI_HELEMENTLAYOUT>;
      table.pfnCreateRenderTargetView = create_rtv;
      table.pfnCalcPrivateRootSignatureSize = compute_root_size;
      table.pfnCreateRootSignature = create_compute_root;
      table.pfnDestroyRootSignature = [](D3D12DDI_HDEVICE, D3D12DDI_HROOTSIGNATURE handle) {
         if (handle.pDrvPrivate) static_cast<RuntimeRoot *>(handle.pDrvPrivate)->~RuntimeRoot();
      };
      table.pfnCalcPrivateShaderSize = compute_shader_size;
      table.pfnCreateComputeShader = create_compute_shader;
      table.pfnCreateVertexShader = create_graphics_shader<true>;
      table.pfnCreatePixelShader = create_graphics_shader<false>;
      table.pfnDestroyShader = [](D3D12DDI_HDEVICE, D3D12DDI_HSHADER handle) {
         if (handle.pDrvPrivate) static_cast<RuntimeShader *>(handle.pDrvPrivate)->~RuntimeShader();
      };
      table.pfnCalcPrivatePipelineStateSize = compute_pipeline_size;
      table.pfnCreatePipelineState = create_compute_pipeline;
      table.pfnDestroyPipelineState = [](D3D12DDI_HDEVICE, D3D12DDI_HPIPELINESTATE handle) {
         if (handle.pDrvPrivate) static_cast<RuntimePipeline *>(handle.pDrvPrivate)->~RuntimePipeline();
      };
#endif
      return S_OK;
   }
   case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D: {
      if (bytes != sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003))
         return E_INVALIDARG;
      auto &table = *static_cast<D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 *>(output);
      table = {};
      table.pfnCopyBufferRegion = runtime_record_copy;
      table.pfnCloseCommandList = runtime_close_list;
      table.pfnResetCommandList = runtime_reset_list;
      table.pfnResourceBarrier = record_barriers;
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
      // The experimental graphics table validates texture handles under the
      // device lock before dispatching to the color-aware callback.
      table.pfnResourceCopy = record_resource_copy;
      table.pfnClearRenderTargetView = record_clear;
      table.pfnCopyTextureRegion = record_color_copy;
      table.pfnResourceCopy = record_resource_copy;
      table.pfnSetGraphicsRootSignature = set_graphics_root;
      table.pfnOMSetRenderTargets = set_targets;
      table.pfnRsSetViewports = set_viewports;
      table.pfnRsSetScissorRects = set_scissors;
      table.pfnIaSetTopology = set_topology;
      table.pfnIASetIndexBuffer = set_index_buffer;
      table.pfnDrawInstanced = record_draw;
      table.pfnDrawIndexedInstanced = record_indexed_draw;
      table.pfnSetPipelineState = set_compute_pipeline;
      table.pfnSetComputeRootSignature = set_compute_root;
      table.pfnSetComputeRootUnorderedAccessView = set_compute_uav;
      table.pfnSetComputeRoot32BitConstant = set_compute_constant;
      table.pfnSetComputeRoot32BitConstants = set_compute_constants;
      table.pfnSetComputeRootConstantBufferView = set_compute_cbv;
      table.pfnSetDescriptorHeaps = set_descriptor_heaps;
      table.pfnSetComputeRootDescriptorTable = set_compute_table;
      table.pfnClearRootArguments = clear_root_arguments;
      table.pfnDispatch = record_dispatch;
#else
      table.pfnResourceCopy = runtime_copy_buffer_resource;
#endif
      return S_OK;
   }
   case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D: {
      if (bytes != sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001))
         return E_INVALIDARG;
      auto &table = *static_cast<D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *>(output);
      table = {};
      table.pfnExecuteCommandLists = runtime_execute;
      table.pfnSignalFence = runtime_fence_operation;
      table.pfnWaitForFence = runtime_fence_operation;
      return S_OK;
   }
   default:
      return DXGI_ERROR_UNSUPPORTED;
   }
}

}
}

extern "C" __declspec(dllexport) HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *request)
{
   using namespace droidvm::adreno;
   if (!request)
      return E_INVALIDARG;
   request->hAdapter = {};
   if (!request->pAdapterFuncs)
      return E_INVALIDARG;
   *request->pAdapterFuncs = {};
   if (!request->hRTAdapter.handle || !request->pAdapterCallbacks ||
       !request->pAdapterCallbacks->pfnQueryAdapterInfoCb)
      return E_INVALIDARG;

   try {
      auto adapter = std::make_shared<Adapter>();
      adapter->runtime = request->hRTAdapter.handle;
      adapter->query = request->pAdapterCallbacks->pfnQueryAdapterInfoCb;
      const HRESULT status = query_adapter(*adapter);
      if (FAILED(status))
         return status;
      {
         const std::lock_guard<std::mutex> lock(adapters_lock);
         adapters.emplace(adapter.get(), adapter);
      }
      *request->pAdapterFuncs = {device_size, create_device, close_adapter, versions,
                                get_caps, optional_tables, fill_table, destroy_device};
      request->hAdapter.pDrvPrivate = adapter.get();
      return S_OK;
   } catch (const std::bad_alloc &) {
      return E_OUTOFMEMORY;
   } catch (...) {
      return E_FAIL;
   }
}
