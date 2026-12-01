/* SPDX-License-Identifier: MIT */
#pragma once

#include "adreno-compute-packet.h"
#include "runtime-copy.h"
#include "runtime-rtv-descriptors.h"

#include <algorithm>

namespace droidvm::adreno {

inline uint32_t color_pitch(const D3D12DDIARG_CREATERESOURCE_0003 &res)
{
   constexpr auto flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                          D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
   if (res.ResourceType != D3D12DDI_RT_TEXTURE2D || !res.Width || res.Width > 16384 ||
       !res.Height || res.Height > 16384 || res.DepthOrArraySize != 1 || res.MipLevels != 1 ||
       !supported_color_format(res.Format) || res.SampleDesc.Count != 1 || res.SampleDesc.Quality ||
       res.Layout != D3D12DDI_TL_UNDEFINED || res.pRowMajorLayout ||
       !(res.Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) || (res.Flags & ~flags) ||
       res.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate || res.ReuseBufferGPUVA.BaseAddress.UMD.Offset)
      return 0;
   return (static_cast<uint32_t>(res.Width) * 4 + 255) & ~255u;
}

inline void APIENTRY color_format_support(D3D12DDI_HDEVICE handle, DXGI_FORMAT format, UINT *out)
{
   if (out)
      *out = handle.pDrvPrivate && supported_color_format(format)
         ? D3D12DDI_FORMAT_SUPPORT_RENDERTARGET : 0;
}

inline void APIENTRY color_sample_levels(D3D12DDI_HDEVICE handle, DXGI_FORMAT format, UINT samples,
                                        D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags, UINT *out)
{
   if (out)
      *out = handle.pDrvPrivate && supported_color_format(format) && samples == 1 && !flags ? 1 : 0;
}

inline std::array<uint32_t, 4> clip_rect(const D3D12DDI_RECT &rect, const Resource &target)
{
   const auto coord = [](LONG position, uint32_t limit) {
      return static_cast<uint32_t>(std::clamp(position, 0L, static_cast<LONG>(limit)));
   };
   return {coord(rect.left, target.width), coord(rect.top, target.height),
           coord(rect.right, target.width), coord(rect.bottom, target.height)};
}

inline void APIENTRY record_clear(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_CPU_DESCRIPTOR_HANDLE target,
                                  const FLOAT color[4], UINT count, const D3D12DDI_RECT *rects)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   RenderTargetView view{};
   const bool valid_view = read_rtv(*list->device, target, view);
   auto *res = view.resource;
   if (list->closed || list->flags != D3D12DDI_COMMAND_QUEUE_FLAG_3D || !valid_view || !color ||
       (count && !rects) || (res && res->heap->device != list->device)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   if (!res)
      return;
   RecordedClear clear{list->copies.size(), res->heap->allocation, res->pitch, res->format, {}, {}};
   for (unsigned i = 0; i < 4; ++i) {
      const double channel = color[i];
      clear.color[i] = channel > 0.0 ? static_cast<uint32_t>(std::min(channel, 1.0) * 255.0 + 0.5) : 0;
   }
   try {
      if (!count) {
         clear.rect = {0, 0, res->width, res->height};
         list->operations.emplace_back(clear);
      }
      for (UINT i = 0; i < count; ++i) {
         clear.rect = clip_rect(rects[i], *res);
         if (clear.rect[0] < clear.rect[2] && clear.rect[1] < clear.rect[3])
            list->operations.emplace_back(clear);
      }
   } catch (const std::bad_alloc &) {
      list_error(*list, E_OUTOFMEMORY);
   }
}

struct ColorCopySurface {
   Resource *resource = nullptr;
   uint64_t offset = 0;
   uint32_t width = 0;
   uint32_t height = 0;
   uint32_t pitch = 0;
   DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

inline ColorCopySurface color_copy_surface(const D3D12DDIARG_BUFFER_PLACEMENT *placement,
                                            D3D12DDIARG_PLACED_RESOURCE layout)
{
   if (!placement)
      return {};
   const auto &base = placement->BaseAddress.UMD;
   auto *res = static_cast<Resource *>(base.hResource.pDrvPrivate);
   if (!res)
      return {};
   if (layout.Layout == D3D12DDI_RL_SELECT_SUBRESOURCE && res->pitch && !base.Offset)
      return {res, 0, res->width, res->height, res->pitch, res->format};
   if (layout.Layout != D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED || !layout.pLayout || res->pitch ||
       base.Offset % 512 || base.Offset > res->bytes)
      return {};
   const auto &p = *static_cast<const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *>(layout.pLayout);
   if (!supported_color_format(p.Format) || !p.PhysicalWidth || !p.PhysicalHeight ||
       p.PhysicalDepth != 1 || p.Pitch % 256 || p.PhysicalWidth > p.Pitch / 4 ||
       uint64_t(p.Pitch) * (p.PhysicalHeight - 1) + uint64_t(p.PhysicalWidth) * 4 > res->bytes - base.Offset)
      return {};
   return {res, base.Offset, p.PhysicalWidth, p.PhysicalHeight, p.Pitch, p.Format};
}

inline void APIENTRY record_color_copy(D3D12DDI_HCOMMANDLIST handle,
   const D3D12DDIARG_BUFFER_PLACEMENT *dst, D3D12DDIARG_PLACED_RESOURCE dst_layout, UINT x, UINT y, UINT z,
   const D3D12DDIARG_BUFFER_PLACEMENT *src, D3D12DDIARG_PLACED_RESOURCE src_layout, const D3D12DDI_BOX *box)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   const auto from = color_copy_surface(src, src_layout);
   const auto to = color_copy_surface(dst, dst_layout);
   if (list->closed || !from.resource || !to.resource || from.format != to.format || z ||
       from.resource->heap->device != list->device || to.resource->heap->device != list->device ||
       from.resource->heap->allocation == to.resource->heap->allocation) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   const D3D12DDI_BOX region = box ? *box :
      D3D12DDI_BOX{0, 0, 0, static_cast<LONG>(from.width), static_cast<LONG>(from.height), 1};
   if (region.Front || region.Back != 1 || region.Left < 0 || region.Top < 0 ||
       region.Right < region.Left || region.Bottom < region.Top ||
       static_cast<UINT>(region.Right) > from.width || static_cast<UINT>(region.Bottom) > from.height ||
       x > to.width || y > to.height ||
       static_cast<UINT>(region.Right - region.Left) > to.width - x ||
       static_cast<UINT>(region.Bottom - region.Top) > to.height - y) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   const uint64_t row_bytes = uint64_t(region.Right - region.Left) * 4;
   const UINT height = static_cast<UINT>(region.Bottom - region.Top);
   if (!row_bytes || !height)
      return;
   auto *source = from.resource->heap->allocation;
   auto *destination = to.resource->heap->allocation;
   try {
      for (UINT row = 0; row < height; ++row) {
         const uint64_t src_offset = from.offset + uint64_t(region.Top + row) * from.pitch + uint64_t(region.Left) * 4;
         const uint64_t dst_offset = to.offset + uint64_t(y + row) * to.pitch + uint64_t(x) * 4;
         RecordedCopy copy{source, destination, {}};
         if (!encode_buffer_copy({source->address, from.resource->bytes, src_offset},
                                 {destination->address, to.resource->bytes, dst_offset}, row_bytes, copy.commands)) {
            list_error(*list, E_INVALIDARG);
            return;
         }
         list->copies.push_back(copy);
      }
   } catch (const std::bad_alloc &) {
      list_error(*list, E_OUTOFMEMORY);
   }
}

inline void APIENTRY record_resource_copy(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_HRESOURCE dst,
                                          D3D12DDI_HRESOURCE src)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   bool buffer = false;
   HRESULT status = S_OK;
   {
      // Resource handles are opaque UMD slots. Validate them against this
      // device while holding the same lock used by resource destruction before
      // reading any fields or entering the texture recording path.
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      const auto *from = find_resource(*list->device, src.pDrvPrivate);
      const auto *to = find_resource(*list->device, dst.pDrvPrivate);
      if (!from || !to || from->bytes != to->bytes || from->pitch != to->pitch ||
          (from->pitch && (from->width != to->width || from->height != to->height))) {
         status = E_INVALIDARG;
      } else if (!from->pitch) {
         buffer = true;
      } else {
         const D3D12DDIARG_BUFFER_PLACEMENT from_base{{{src, 0}}}, to_base{{{dst, 0}}};
         const D3D12DDIARG_PLACED_RESOURCE image{D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr};
         record_color_copy(handle, &to_base, image, 0, 0, 0, &from_base, image, nullptr);
         return;
      }
   }
   if (FAILED(status)) {
      list_error(*list, status);
      return;
   }
   if (buffer) {
      runtime_copy_buffer_resource(handle, dst, src);
      return;
   }
}

inline void APIENTRY record_barriers(D3D12DDI_HCOMMANDLIST handle, UINT count,
                                     const D3D12DDIARG_RESOURCE_BARRIER_0003 *barriers)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status) || !count)
      return;
   if (list->closed || !barriers) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   // These resources keep a single linear layout. Each writing operation
   // flushes its cache and retires before the following operation executes.
   for (UINT i = 0; i < count; ++i) {
      const auto &barrier = barriers[i];
      if (barrier.Flags) {
         list_error(*list, DXGI_ERROR_UNSUPPORTED);
         return;
      }
      const Resource *resource;
      if (barrier.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION) {
         constexpr UINT supported = D3D12DDI_RESOURCE_STATE_RENDER_TARGET |
            D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS | D3D12DDI_RESOURCE_STATE_COPY_DEST |
            D3D12DDI_RESOURCE_STATE_COPY_SOURCE;
         const auto &transition = barrier.Transition;
         resource = static_cast<const Resource *>(transition.hResource.pDrvPrivate);
         if (!resource || (transition.Subresource && transition.Subresource != UINT32_MAX) ||
             ((transition.StateBefore | transition.StateAfter) & ~supported)) {
            list_error(*list, E_INVALIDARG);
            return;
         }
      } else if (barrier.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV) {
         resource = static_cast<const Resource *>(barrier.UAV.hResource.pDrvPrivate);
      } else {
         list_error(*list, DXGI_ERROR_UNSUPPORTED);
         return;
      }
      if (resource && resource->heap->device != list->device) {
         list_error(*list, E_INVALIDARG);
         return;
      }
   }
}

}
