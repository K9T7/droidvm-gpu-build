/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-compute.h"
#include "runtime-color.h"

#include <cmath>

namespace droidvm::adreno {

inline bool matches_signature(const D3D12DDIARG_SIGNATURE_ENTRY *entry, D3D10_SB_NAME semantic,
                              D3D10_SB_REGISTER_COMPONENT_TYPE type, uint8_t mask)
{
   return entry && entry->SystemValue == semantic && entry->RegisterComponentType == type &&
      !entry->Register && entry->Mask == mask && !entry->MinPrecision;
}

inline bool translate_graphics_tokens(const UINT *tokens, const D3D12DDIARG_STAGE_IO_SIGNATURES *signature,
                                      bool vertex, std::vector<uint32_t> &spirv)
{
   if (!signature || !tokens || tokens[1] < 2 || tokens[1] > 16384 ||
       (tokens[0] & ~1u) != (vertex ? 0x00010050u : 0x00000050u) ||
       signature->NumInputSignatureEntries != static_cast<UINT>(vertex) ||
       signature->NumOutputSignatureEntries != 1 ||
       !matches_signature(signature->pOutputSignatureDeprecated,
                          vertex ? D3D10_SB_NAME_POSITION : D3D10_SB_NAME_UNDEFINED,
                          D3D10_SB_REGISTER_COMPONENT_FLOAT32, 0xf) ||
       (vertex && !matches_signature(signature->pInputSignatureDeprecated, D3D10_SB_NAME_VERTEX_ID,
                                    D3D10_SB_REGISTER_COMPONENT_UINT32, 1)))
      return false;

   // Reconstruct the DXBC signatures from the admitted WDK stage signatures.
   std::vector<uint32_t> container{0x43425844, 0, 0, 0, 0, 1, 0, 3, 44, 0, 0};
   if (vertex) {
      const uint32_t input[]{0x4e475349, 44, 1, 8, 32, 0, D3D10_SB_NAME_VERTEX_ID,
                             D3D10_SB_REGISTER_COMPONENT_UINT32, 0, 0x101,
                             0x565f5653, 0x65747265, 0x00444978}; // SV_VertexID
      container.insert(container.end(), std::begin(input), std::end(input));
   } else {
      container.insert(container.end(), {0x4e475349, 8, 0, 8});
   }
   container[9] = container.size() * sizeof(uint32_t);
   const uint32_t output[]{0x4e47534f, 44, 1, 8, 32, 0,
      uint32_t(vertex ? D3D10_SB_NAME_POSITION : D3D10_SB_NAME_UNDEFINED),
      D3D10_SB_REGISTER_COMPONENT_FLOAT32, 0, 0xf,
      0x505f5653, 0x7469736f, 0x006e6f69}; // SV_Position
   container.insert(container.end(), std::begin(output), std::end(output));
   if (!vertex) {
      container[container.size() - 3] = 0x545f5653;
      container[container.size() - 2] = 0x65677261;
      container.back() = 0x74; // SV_Target
   }
   container[10] = container.size() * sizeof(uint32_t);
   container.insert(container.end(), {0x58454853, tokens[1] * 4});
   container.insert(container.end(), tokens, tokens + tokens[1]);
   container[6] = container.size() * sizeof(uint32_t);
   return translate_dxbc(container.data(), container.size(), spirv);
}

template <bool Vertex>
inline void APIENTRY create_graphics_shader(D3D12DDI_HDEVICE handle, const UINT *tokens,
   D3D12DDI_HROOTSIGNATURE root_handle, D3D12DDI_HSHADER shader_handle,
   const D3D12DDIARG_STAGE_IO_SIGNATURES *signature, D3D12DDI_CREATE_SHADER_FLAGS flags)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   const auto *root = static_cast<const RuntimeRoot *>(root_handle.pDrvPrivate);
   if (!device || !shader_handle.pDrvPrivate)
      return;
   auto *shader = new (shader_handle.pDrvPrivate) RuntimeShader{device, nullptr, {}};
   try {
      std::vector<uint32_t> spirv;
      if (!flags && root && root->device == device && !root->compute &&
          translate_graphics_tokens(tokens, signature, Vertex, spirv)) {
         std::array<uint32_t, native_page / sizeof(uint32_t)> binary;
         auto graphics = std::make_shared<GraphicsShader>();
         const size_t size = compile_graphics_stage(spirv.data(), spirv.size(), device->gpu_id,
            device->chip_id, Vertex, &graphics->registers, binary.data(), sizeof(binary));
         if (size && !(size % sizeof(uint32_t))) {
            graphics->machine_code.assign(binary.data(), binary.data() + size / sizeof(uint32_t));
            shader->graphics = std::move(graphics);
            shader->vertex = Vertex;
            shader->root = root;
            return;
         }
      }
   } catch (const std::bad_alloc &) {
      device->report_error({device->domain.runtime_device}, E_OUTOFMEMORY);
      return;
   }
   device->report_error({device->domain.runtime_device}, DXGI_ERROR_UNSUPPORTED);
}

inline void APIENTRY set_graphics_root(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_HROOTSIGNATURE root_handle)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   const auto *root = static_cast<const RuntimeRoot *>(root_handle.pDrvPrivate);
   if (list && root && (root->device != list->device || root->compute))
      list_error(*list, E_INVALIDARG);
   else if (list)
      list->graphics_root = root;
}

inline void APIENTRY set_targets(D3D12DDI_HCOMMANDLIST handle, UINT count,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *targets, BOOL, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *depth)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list)
      return;
   list->render_target = nullptr;
   if (count > 1 || (count && !targets) || (depth && depth->ptr)) {
      list_error(*list, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   RenderTargetView target{};
   const bool valid = !count || read_rtv(*list->device, targets[0], target);
   const auto *res = target.resource;
   if (!valid || (res && res->heap->device != list->device))
      list_error(*list, E_INVALIDARG);
   else
      list->render_target = res;
}

inline void APIENTRY set_viewports(D3D12DDI_HCOMMANDLIST handle, UINT count, const D3D12DDI_VIEWPORT *viewport)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (list && (count > 1 || (count && !viewport)))
      list_error(*list, DXGI_ERROR_UNSUPPORTED);
   else if (list)
      list->viewport = count ? *viewport : D3D12DDI_VIEWPORT{};
}

inline void APIENTRY set_scissors(D3D12DDI_HCOMMANDLIST handle, UINT count, const D3D12DDI_RECT *rect)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (list && (count > 1 || (count && !rect)))
      list_error(*list, DXGI_ERROR_UNSUPPORTED);
   else if (list)
      list->scissor = count ? *rect : D3D12DDI_RECT{};
}

inline void APIENTRY set_topology(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_PRIMITIVE_TOPOLOGY topology)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (list)
      list->topology = topology;
}

inline void APIENTRY set_index_buffer(D3D12DDI_HCOMMANDLIST handle, const D3D12DDI_INDEX_BUFFER_VIEW *view)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (list)
      list->index = view ? *view : D3D12DDI_INDEX_BUFFER_VIEW{};
}

inline void record_triangle(D3D12DDI_HCOMMANDLIST handle, UINT vertices, UINT instances,
                            UINT first, INT base_vertex, UINT start_instance, bool indexed)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status) || !vertices || !instances)
      return;
   const auto *pipeline = static_cast<const RuntimePipeline *>(list->pipeline);
   const auto *target = list->render_target;
   if (list->closed || list->flags != D3D12DDI_COMMAND_QUEUE_FLAG_3D ||
       !pipeline || !pipeline->vertex || pipeline->root != list->graphics_root || !target ||
       pipeline->color_format != target->format ||
       vertices != 3 || instances != 1 || (!indexed && first) || base_vertex || start_instance ||
       list->topology != D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
      list_error(*list, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   const auto &vp = list->viewport;
   if (!(vp.TopLeftX >= 0 && vp.TopLeftY >= 0 && vp.Width >= 0 && vp.Height >= 0 &&
         vp.TopLeftX + vp.Width <= target->width && vp.TopLeftY + vp.Height <= target->height &&
         vp.MinDepth >= 0 && vp.MaxDepth <= 1 && vp.MaxDepth >= vp.MinDepth)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   const auto rect = clip_rect(list->scissor, *target);
   if (!vp.Width || !vp.Height || rect[0] >= rect[2] || rect[1] >= rect[3])
      return;
   RecordedDraw draw{list->copies.size(), target->heap->allocation, target->pitch, target->format, rect,
      {vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height, vp.MinDepth, vp.MaxDepth},
      pipeline->raster, pipeline->vertex, pipeline->pixel};
   if (indexed) {
      const auto &view = list->index;
      const auto stride = view.Format == DXGI_FORMAT_R16_UINT ? 2u : view.Format == DXGI_FORMAT_R32_UINT ? 4u : 0u;
      if (!stride || !view.BufferLocation || view.BufferLocation % stride || view.SizeInBytes % stride ||
          uint64_t(first) + vertices > view.SizeInBytes / stride) {
         list_error(*list, E_INVALIDARG);
         return;
      }
      {
         const std::lock_guard<std::mutex> lock(list->device->mutex);
         const auto &allocations = list->device->allocations;
         const auto after = allocations.upper_bound(view.BufferLocation);
         if (after != allocations.begin()) {
            auto &buffer = std::prev(after)->second;
            const uint64_t offset = view.BufferLocation - buffer.address;
            if (offset < buffer.buffer_bytes && view.SizeInBytes <= buffer.buffer_bytes - offset)
               draw.index_allocation = &buffer;
         }
      }
      if (!draw.index_allocation) {
         list_error(*list, E_INVALIDARG);
         return;
      }
      draw.index = {view.BufferLocation, stride, first, view.SizeInBytes / stride};
   }
   try {
      list->operations.emplace_back(std::move(draw));
   } catch (const std::bad_alloc &) {
      list_error(*list, E_OUTOFMEMORY);
   }
}

inline void APIENTRY record_draw(D3D12DDI_HCOMMANDLIST handle, UINT vertices, UINT instances,
                                 UINT start_vertex, UINT start_instance)
{
   record_triangle(handle, vertices, instances, start_vertex, 0, start_instance, false);
}

inline void APIENTRY record_indexed_draw(D3D12DDI_HCOMMANDLIST handle, UINT indices, UINT instances,
                                         UINT first_index, INT base_vertex, UINT start_instance)
{
   record_triangle(handle, indices, instances, first_index, base_vertex, start_instance, true);
}

constexpr size_t graphics_completion_offset = native_page - 8;

inline HRESULT upload_graphics_program(RuntimeQueue &queue, const RecordedDraw &draw, uint64_t &ps_address)
{
   const auto &vs = draw.vertex->machine_code;
   const auto &ps = draw.pixel->machine_code;
   const auto vs_bytes = vs.size() * sizeof(uint32_t);
   const auto ps_bytes = ps.size() * sizeof(uint32_t);
   const auto ps_offset = (vs_bytes + 127) & ~size_t(127);
   if (!vs_bytes || !ps_bytes || ps_offset + ps_bytes > graphics_completion_offset)
      return DXGI_ERROR_UNSUPPORTED;
   if (queue.graphics_vertex == draw.vertex && queue.graphics_pixel == draw.pixel) {
      ps_address = queue.graphics_program->address + ps_offset;
      return S_OK;
   }
   auto &device = *queue.device;
   HRESULT status = queue.graphics_program ? S_OK :
      allocate(device, native_page, native_page, nullptr, &queue.graphics_program);
   if (FAILED(status))
      return status;

   void *map = nullptr;
   status = lock_allocation(device, *queue.graphics_program, &map);
   if (FAILED(status))
      return status;
   std::memcpy(map, vs.data(), vs_bytes);
   std::memcpy(static_cast<unsigned char *>(map) + ps_offset, ps.data(), ps_bytes);
   status = unlock_allocation(device, *queue.graphics_program);
   if (SUCCEEDED(status)) {
      queue.graphics_vertex = draw.vertex;
      queue.graphics_pixel = draw.pixel;
      ps_address = queue.graphics_program->address + ps_offset;
   }
   return status;
}

}
