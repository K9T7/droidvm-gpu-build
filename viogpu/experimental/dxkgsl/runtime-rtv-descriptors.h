/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-copy.h"
#include <algorithm>

namespace droidvm::adreno {

struct RenderTargetView {
   Resource *resource = nullptr;
};

struct RenderTargetHeap {
   Device *device;
   std::vector<RenderTargetView> views;
   RenderTargetHeap *next = nullptr;
};

// The caller holds device.mutex. Validate integer offsets before forming a
// pointer; a descriptor handle from another device or heap is never dereferenced.
inline RenderTargetView *rtv_range(Device &device, D3D12DDI_CPU_DESCRIPTOR_HANDLE handle, UINT count)
{
   for (auto *heap = device.render_target_heaps; heap; heap = heap->next) {
      const auto base = reinterpret_cast<SIZE_T>(heap->views.data());
      if (handle.ptr < base)
         continue;
      const auto offset = handle.ptr - base;
      if (offset % sizeof(RenderTargetView))
         continue;
      const auto index = offset / sizeof(RenderTargetView);
      if (index < heap->views.size() && count <= heap->views.size() - index)
         return heap->views.data() + index;
   }
   return nullptr;
}

inline bool read_rtv(Device &device, D3D12DDI_CPU_DESCRIPTOR_HANDLE handle, RenderTargetView &out)
{
   const std::lock_guard<std::mutex> lock(device.mutex);
   const auto *view = rtv_range(device, handle, 1);
   out = view ? *view : RenderTargetView{};
   return view != nullptr;
}

inline SIZE_T APIENTRY rtv_heap_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc)
{
   return handle.pDrvPrivate && desc && desc->Type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV &&
          desc->NumDescriptors && desc->NumDescriptors <= (1u << 20) && desc->NodeMask <= 1 &&
          desc->Flags == D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE ? sizeof(RenderTargetHeap) : 0;
}

inline HRESULT APIENTRY create_rtv_heap(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
                                        D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!target.pDrvPrivate || !rtv_heap_size(handle, desc))
      return E_INVALIDARG;
   const std::lock_guard<std::mutex> lock(device->mutex);
   for (auto *heap = device->render_target_heaps; heap; heap = heap->next)
      if (heap == target.pDrvPrivate)
         return E_INVALIDARG;
   try {
      auto *heap = new (target.pDrvPrivate) RenderTargetHeap{
         device, std::vector<RenderTargetView>(desc->NumDescriptors), device->render_target_heaps};
      device->render_target_heaps = heap;
   } catch (const std::bad_alloc &) {
      return E_OUTOFMEMORY;
   }
   return S_OK;
}

inline void APIENTRY destroy_rtv_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !target.pDrvPrivate)
      return;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      for (auto **slot = &device->render_target_heaps; *slot; slot = &(*slot)->next) {
         if (*slot == target.pDrvPrivate) {
            auto *heap = *slot;
            *slot = heap->next;
            heap->~RenderTargetHeap();
            return;
         }
      }
   }
   device->report_error({device->domain.runtime_device}, E_INVALIDARG);
}

inline UINT APIENTRY rtv_stride(D3D12DDI_HDEVICE handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   return handle.pDrvPrivate && type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV ? sizeof(RenderTargetView) : 0;
}

inline D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY rtv_start(D3D12DDI_HDEVICE handle, D3D12DDI_HDESCRIPTORHEAP target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return {};
   const std::lock_guard<std::mutex> lock(device->mutex);
   for (auto *heap = device->render_target_heaps; heap; heap = heap->next)
      if (heap == target.pDrvPrivate)
         return {reinterpret_cast<SIZE_T>(heap->views.data())};
   return {};
}

inline void APIENTRY create_rtv(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *desc,
                                D3D12DDI_CPU_DESCRIPTOR_HANDLE target)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   {
      const std::lock_guard<std::mutex> lock(device->mutex);
      auto *view = rtv_range(*device, target, 1);
      auto *res = desc ? static_cast<Resource *>(desc->hDrvResource.pDrvPrivate) : nullptr;
      if (view && (!desc || (desc->ResourceDimension == D3D12DDI_RD_TEXTURE2D &&
          supported_color_format(desc->Format) && !desc->Tex2D.MipSlice && !desc->Tex2D.FirstArraySlice &&
          desc->Tex2D.ArraySize == 1 && !desc->Tex2D.PlaneSlice &&
          (!res || (res->pitch && res->format == desc->Format && res->heap->device == device))))) {
         view->resource = res;
         return;
      }
   }
   device->report_error({device->domain.runtime_device}, E_INVALIDARG);
}

template <typename View, typename Resolve>
inline HRESULT copy_descriptor_ranges(Device &device,
   UINT destination_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *destinations, const UINT *destination_sizes,
   UINT source_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *sources, const UINT *source_sizes,
   Resolve resolve)
{
   if ((destination_count && !destinations) || (source_count && !sources))
      return E_INVALIDARG;
   const std::lock_guard<std::mutex> lock(device.mutex);
   const auto size = [](const UINT *sizes, UINT index) { return sizes ? sizes[index] : 1u; };
   uint64_t total_destination = 0, total_source = 0;
   for (UINT i = 0; i < destination_count; ++i) {
      const UINT count = size(destination_sizes, i);
      if (count && !resolve(destinations[i], count, false))
         return E_INVALIDARG;
      total_destination += count;
   }
   for (UINT i = 0; i < source_count; ++i) {
      const UINT count = size(source_sizes, i);
      if (count && !resolve(sources[i], count, true))
         return E_INVALIDARG;
      total_source += count;
   }
   if (total_destination != total_source)
      return E_INVALIDARG;
   // Validate every range and collect the source before any destination write.
   // Allocation failure or an invalid later range leaves all targets unchanged.
   try {
      std::vector<View> values;
      if (total_source > values.max_size())
         return E_OUTOFMEMORY;
      values.reserve(static_cast<size_t>(total_source));
      for (UINT i = 0; i < source_count; ++i) {
         const UINT count = size(source_sizes, i);
         if (count) {
            const auto *source = resolve(sources[i], count, true);
            values.insert(values.end(), source, source + count);
         }
      }
      size_t offset = 0;
      for (UINT i = 0; i < destination_count; ++i) {
         const UINT count = size(destination_sizes, i);
         if (count) {
            auto *destination = resolve(destinations[i], count, false);
            std::copy_n(values.data() + offset, count, destination);
            offset += count;
         }
      }
   } catch (const std::bad_alloc &) {
      return E_OUTOFMEMORY;
   }
   return S_OK;
}

inline HRESULT copy_rtv_ranges(Device &device,
   UINT destination_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *destinations, const UINT *destination_sizes,
   UINT source_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *sources, const UINT *source_sizes,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   if (type != D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV)
      return E_INVALIDARG;
   return copy_descriptor_ranges<RenderTargetView>(device, destination_count, destinations, destination_sizes,
      source_count, sources, source_sizes, [&device](auto handle, UINT count, bool) {
         return rtv_range(device, handle, count);
      });
}

inline void APIENTRY copy_rtv_descriptors(D3D12DDI_HDEVICE handle,
   UINT destination_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *destinations, const UINT *destination_sizes,
   UINT source_count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *sources, const UINT *source_sizes,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device)
      return;
   const HRESULT status = copy_rtv_ranges(*device, destination_count, destinations, destination_sizes,
                                         source_count, sources, source_sizes, type);
   if (FAILED(status))
      device->report_error({device->domain.runtime_device}, status);
}

inline void APIENTRY copy_rtv_descriptors_simple(D3D12DDI_HDEVICE handle, UINT count,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE destination, D3D12DDI_CPU_DESCRIPTOR_HANDLE source,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   copy_rtv_descriptors(handle, 1, &destination, &count, 1, &source, &count, type);
}

} // namespace droidvm::adreno
