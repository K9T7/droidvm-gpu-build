/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-rtv-descriptors.h"
#include <atomic>

namespace droidvm::adreno {

enum class BufferDescriptorKind { empty, cbv, uav };
struct BufferDescriptor {
   BufferDescriptorKind kind = BufferDescriptorKind::empty;
   std::weak_ptr<HeapStorage> storage;
   uint64_t address = 0;
   uint64_t bytes = 0;
   D3DKMT_HANDLE allocation = 0;
   UINT stride = 0;
   DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct BufferDescriptorHeap {
   Device *device;
   std::vector<BufferDescriptor> views;
   D3D12DDI_DESCRIPTOR_HEAP_FLAGS flags;
   uint64_t gpu_base;
   BufferDescriptorHeap *next;
};

// GPU descriptor handles are opaque monotonically allocated tokens. They never
// alias the CPU payload pointer and are never reused after a heap is destroyed.
inline std::atomic<uint64_t> next_descriptor_gpu{UINT64_C(0x8000000000000000)};

inline BufferDescriptorHeap *find_buffer_descriptor_heap(Device &device, const void *handle)
{
   for (auto *heap = device.buffer_descriptor_heaps; heap; heap = heap->next)
      if (heap == handle)
         return heap;
   return nullptr;
}

inline BufferDescriptor *buffer_descriptor_range(Device &device, D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                                 UINT count, bool source = false)
{
   for (auto *heap = device.buffer_descriptor_heaps; heap; heap = heap->next) {
      if (source && (heap->flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE))
         continue;
      const auto base = reinterpret_cast<SIZE_T>(heap->views.data());
      if (handle.ptr < base)
         continue;
      const auto offset = handle.ptr - base;
      if (offset % sizeof(BufferDescriptor))
         continue;
      const auto index = offset / sizeof(BufferDescriptor);
      if (index < heap->views.size() && count <= heap->views.size() - index)
         return heap->views.data() + index;
   }
   return nullptr;
}

inline BufferDescriptor *gpu_buffer_descriptor(BufferDescriptorHeap &heap, uint64_t handle)
{
   if (!(heap.flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) || handle < heap.gpu_base)
      return nullptr;
   const uint64_t offset = handle - heap.gpu_base;
   if (offset % sizeof(BufferDescriptor) || offset / sizeof(BufferDescriptor) >= heap.views.size())
      return nullptr;
   return &heap.views[static_cast<size_t>(offset / sizeof(BufferDescriptor))];
}

inline SIZE_T APIENTRY descriptor_heap_size(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc)
{
   if (!handle.pDrvPrivate || !desc)
      return 0;
   if (desc->Type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV)
      return rtv_heap_size(handle, desc);
   const auto allowed = D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE | D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   return desc->Type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV && desc->NumDescriptors &&
      desc->NumDescriptors <= (1u << 20) && desc->NodeMask <= 1 &&
      (desc->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE) && !(static_cast<UINT>(desc->Flags) & ~static_cast<UINT>(allowed))
      ? sizeof(BufferDescriptorHeap) : 0;
}

inline HRESULT APIENTRY create_descriptor_heap(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc, D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!target.pDrvPrivate || !descriptor_heap_size(handle, desc))
      return E_INVALIDARG;
   if (desc->Type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV) {
      {
         const std::lock_guard<std::mutex> lock(device->mutex);
         if (find_buffer_descriptor_heap(*device, target.pDrvPrivate))
            return E_INVALIDARG;
      }
      return create_rtv_heap(handle, desc, target);
   }
   const std::lock_guard<std::mutex> lock(device->mutex);
   if (find_buffer_descriptor_heap(*device, target.pDrvPrivate))
      return E_INVALIDARG;
   for (auto *heap = device->render_target_heaps; heap; heap = heap->next)
      if (heap == target.pDrvPrivate)
         return E_INVALIDARG;
   try {
      std::vector<BufferDescriptor> views(desc->NumDescriptors);
      const uint64_t span = uint64_t(desc->NumDescriptors + 1) * sizeof(BufferDescriptor);
      uint64_t base = next_descriptor_gpu.load();
      do {
         if (base > UINT64_MAX - span)
            return E_OUTOFMEMORY;
      } while (!next_descriptor_gpu.compare_exchange_weak(base, base + span));
      auto *heap = new (target.pDrvPrivate) BufferDescriptorHeap{
         device, std::move(views), desc->Flags, base, device->buffer_descriptor_heaps};
      device->buffer_descriptor_heaps = heap;
   } catch (const std::bad_alloc &) {
      return E_OUTOFMEMORY;
   }
   return S_OK;
}

inline void APIENTRY destroy_descriptor_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      for (auto **slot = &device->buffer_descriptor_heaps; *slot; slot = &(*slot)->next) {
         if (*slot == target.pDrvPrivate) {
            auto *heap = *slot;
            *slot = heap->next;
            heap->~BufferDescriptorHeap();
            return;
         }
      }
   }
   destroy_rtv_heap(handle, target);
}

inline UINT APIENTRY descriptor_stride(D3D12DDI_HDEVICE handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   return handle.pDrvPrivate && type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV
      ? sizeof(BufferDescriptor) : rtv_stride(handle, type);
}

inline D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY cpu_descriptor_start(D3D12DDI_HDEVICE handle,
   D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return {};
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      if (auto *heap = find_buffer_descriptor_heap(*device, target.pDrvPrivate))
         return {reinterpret_cast<SIZE_T>(heap->views.data())};
   }
   return rtv_start(handle, target);
}

inline D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY gpu_descriptor_start(D3D12DDI_HDEVICE handle,
   D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return {};
   const std::lock_guard<std::mutex> lock(device->mutex);
   const auto *heap = find_buffer_descriptor_heap(*device, target.pDrvPrivate);
   return heap && (heap->flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)
      ? D3D12DDI_GPU_DESCRIPTOR_HANDLE{heap->gpu_base} : D3D12DDI_GPU_DESCRIPTOR_HANDLE{};
}

// The caller holds device.mutex. Weak storage identity detects a destroyed
// resource backing without retaining it or dereferencing a stale resource slot.
inline bool live_buffer_descriptor(Device &device, const BufferDescriptor &view)
{
   const auto storage = view.storage.lock();
   if (!storage || storage->device != &device || !storage->allocation || !view.bytes)
      return false;
   const auto &allocation = *storage->allocation;
   const auto found = device.allocations.find(allocation.address);
   return found != device.allocations.end() && &found->second == &allocation &&
      allocation.handle == view.allocation && view.address >= allocation.address &&
      view.address - allocation.address <= allocation.bytes &&
      view.bytes <= allocation.bytes - (view.address - allocation.address);
}

inline BufferDescriptor buffer_view(BufferDescriptorKind kind, const Resource &resource,
   uint64_t offset, uint64_t bytes, UINT stride = 0, DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN)
{
   BufferDescriptor result{};
   if (!resource.storage || resource.storage.get() != resource.heap || !resource.heap ||
       !resource.heap->allocation || resource.pitch || !bytes || offset > resource.bytes ||
       bytes > resource.bytes - offset)
      return result;
   const auto &allocation = *resource.heap->allocation;
   if (resource.offset > allocation.bytes || resource.bytes > allocation.bytes - resource.offset ||
       allocation.address > UINT64_MAX - allocation.bytes)
      return result;
   result.kind = kind;
   result.storage = resource.storage;
   result.address = allocation.address + resource.offset + offset;
   result.bytes = bytes;
   result.allocation = allocation.handle;
   result.stride = stride;
   result.format = format;
   return result;
}

inline void APIENTRY create_cbv(D3D12DDI_HDEVICE handle,
   const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *desc, D3D12DDI_CPU_DESCRIPTOR_HANDLE target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      auto *slot = buffer_descriptor_range(*device, target, 1);
      if (slot && !desc) {
         *slot = {}; slot->kind = BufferDescriptorKind::cbv;
         return;
      }
      if (slot && desc && desc->BufferLocation && !(desc->BufferLocation % 256) && !desc->Padding &&
          desc->SizeInBytes && desc->SizeInBytes <= 65536 && !(desc->SizeInBytes % 256)) {
         for (auto *resource = device->resources; resource; resource = resource->next) {
            if (!resource->heap || !resource->heap->allocation)
               continue;
            const uint64_t base = resource->heap->allocation->address + resource->offset;
            if (desc->BufferLocation < base)
               continue;
            auto value = buffer_view(BufferDescriptorKind::cbv, *resource,
                                      desc->BufferLocation - base, desc->SizeInBytes);
            if (live_buffer_descriptor(*device, value)) {
               *slot = std::move(value);
               return;
            }
         }
      }
   }
   device->report_error({device->domain.runtime_device}, E_INVALIDARG);
}

inline void APIENTRY create_buffer_uav(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *desc, D3D12DDI_CPU_DESCRIPTOR_HANDLE target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      auto *slot = buffer_descriptor_range(*device, target, 1);
      if (slot && desc && desc->ResourceDimension == D3D12DDI_RD_BUFFER &&
          !desc->Buffer.hDrvCounterResource.pDrvPrivate && !desc->Buffer.CounterOffsetInBytes &&
          desc->Buffer.NumElements) {
         const auto &buffer = desc->Buffer;
         UINT stride = 0;
         if (desc->Format == DXGI_FORMAT_UNKNOWN && !buffer.Flags &&
             buffer.StructureByteStride && buffer.StructureByteStride <= 2048 && !(buffer.StructureByteStride % 4))
            stride = buffer.StructureByteStride;
         else if (desc->Format == DXGI_FORMAT_R32_UINT && !buffer.StructureByteStride && !buffer.Flags)
            stride = 4;
         else if (desc->Format == DXGI_FORMAT_R32_TYPELESS && !buffer.StructureByteStride &&
                  buffer.Flags == D3D12DDI_BUFFER_UAV_FLAG_RAW)
            stride = 4;
         if (stride && !desc->hDrvResource.pDrvPrivate) {
            *slot = {}; slot->kind = BufferDescriptorKind::uav;
            slot->stride = stride; slot->format = desc->Format;
            return;
         }
         auto *resource = find_resource(*device, desc->hDrvResource.pDrvPrivate);
         if (stride && resource && buffer.FirstElement <= resource->bytes / stride &&
             buffer.NumElements <= resource->bytes / stride - buffer.FirstElement) {
            auto value = buffer_view(BufferDescriptorKind::uav, *resource,
               buffer.FirstElement * stride, uint64_t(buffer.NumElements) * stride, stride, desc->Format);
            if (live_buffer_descriptor(*device, value)) {
               const auto &allocation = *resource->heap->allocation;
               const auto offset = value.address - allocation.address;
               if (offset <= allocation.uav_bytes && value.bytes <= allocation.uav_bytes - offset) {
                  *slot = std::move(value);
                  return;
               }
            }
         }
      }
   }
   device->report_error({device->domain.runtime_device}, E_INVALIDARG);
}

inline void APIENTRY copy_descriptors(D3D12DDI_HDEVICE handle,
   UINT destination_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *destinations, const UINT *destination_sizes,
   UINT source_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *sources, const UINT *source_sizes,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   if (type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV) {
      copy_rtv_descriptors(handle, destination_count, destinations, destination_sizes,
                           source_count, sources, source_sizes, type);
      return;
   }
   const HRESULT status = type != D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ? E_INVALIDARG :
      copy_descriptor_ranges<BufferDescriptor>(*device, destination_count, destinations, destination_sizes,
         source_count, sources, source_sizes, [device](auto start, UINT count, bool source) {
            return buffer_descriptor_range(*device, start, count, source);
         });
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

inline void APIENTRY copy_descriptors_simple(D3D12DDI_HDEVICE handle, UINT count,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE destination, D3D12DDI_CPU_DESCRIPTOR_HANDLE source,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   copy_descriptors(handle, 1, &destination, &count, 1, &source, &count, type);
}

} // namespace droidvm::adreno
