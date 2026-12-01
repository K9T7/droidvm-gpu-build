/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-graphics-shader.h"

namespace droidvm::adreno {

class GraphicsBatch {
public:
   explicit GraphicsBatch(RuntimeQueue &queue) : queue(queue) {}

   HRESULT submit()
   {
      if (!words)
         return S_OK;
      HRESULT status = command_allocation(queue);
      if (FAILED(status))
         return status;
      auto &device = *queue.device;
      void *map = nullptr;
      status = lock_allocation(device, *queue.command, &map);
      if (FAILED(status))
         return status;
      const uint32_t bytes = words * sizeof(uint32_t);
      std::memcpy(map, commands.data(), bytes);
      status = unlock_allocation(device, *queue.command);
      if (FAILED(status))
         return status;

      references[0] = {queue.command, VIOGPU_WDDM_REFERENCE_READ};
      switch (reference_count) {
      case 2: status = render_references<2>(queue, references.data(), bytes); break;
      case 3: status = render_references<3>(queue, references.data(), bytes); break;
      case 4: status = render_references<4>(queue, references.data(), bytes); break;
      case 5: status = render_references<5>(queue, references.data(), bytes); break;
      default: return E_FAIL;
      }
      if (SUCCEEDED(status)) {
         words = 0;
         reference_count = 1;
         contains_copy = false;
         contains_clear = false;
      }
      return status;
   }

   HRESULT append(const RecordedCopy &copy)
   {
      if (contains_clear) {
         const HRESULT status = submit();
         if (FAILED(status))
            return status;
      }
      const HRESULT status = append(copy.commands.data(), copy.commands.size(),
         {copy.destination, VIOGPU_WDDM_REFERENCE_WRITE}, {copy.source, VIOGPU_WDDM_REFERENCE_READ});
      if (SUCCEEDED(status))
         contains_copy = true;
      return status;
   }

   HRESULT append(const RecordedClear &clear)
   {
      // Keep 2D writes and CP DMA in separate retired batches so each engine
      // observes the other engine's completed accesses at the transition.
      if (contains_copy) {
         const HRESULT status = submit();
         if (FAILED(status))
            return status;
      }
      auto &device = *queue.device;
      std::array<uint32_t, 256> packet;
      const auto count = encode_color_clear(packet.data(), packet.size(), device.gpu_id,
         device.chip_id, device.gmem_bytes, clear.destination->address, clear.pitch,
         clear.format == DXGI_FORMAT_B8G8R8A8_UNORM, clear.rect.data(), clear.color.data());
      const HRESULT status = append(packet.data(), count, {clear.destination, VIOGPU_WDDM_REFERENCE_WRITE});
      if (SUCCEEDED(status))
         contains_clear = true;
      return status;
   }

   HRESULT append(const RecordedDraw &draw)
   {
      // A preceding DMA read must retire before the rasterizer writes to its source.
      if (contains_copy || (index_of(queue.graphics_program) < reference_count &&
          (queue.graphics_vertex != draw.vertex || queue.graphics_pixel != draw.pixel))) {
         const HRESULT submitted = submit();
         if (FAILED(submitted))
            return submitted;
      }
      uint64_t ps_address = 0;
      const HRESULT status = upload_graphics_program(queue, draw, ps_address);
      if (FAILED(status))
         return status;
      auto &device = *queue.device;
      std::array<uint32_t, native_page / sizeof(uint32_t)> packet;
      const size_t count = encode_triangle(packet.data(), packet.size(), device.gpu_id, device.chip_id,
         device.gmem_bytes, draw.destination->address, draw.pitch, draw.format == DXGI_FORMAT_B8G8R8A8_UNORM,
         draw.rect.data(), draw.viewport.data(), &draw.raster,
         queue.graphics_program->address, &draw.vertex->registers, ps_address, &draw.pixel->registers,
         queue.graphics_program->address + graphics_completion_offset, draw.index_allocation ? &draw.index : nullptr);
      return append(packet.data(), count, {draw.destination, VIOGPU_WDDM_REFERENCE_WRITE},
                    {queue.graphics_program, VIOGPU_WDDM_REFERENCE_READ | VIOGPU_WDDM_REFERENCE_WRITE},
                    {draw.index_allocation, VIOGPU_WDDM_REFERENCE_READ});
   }

   HRESULT append(const RecordedDispatch &dispatch)
   {
      const HRESULT status = submit();
      return FAILED(status) ? status : submit_dispatch(queue, dispatch);
   }

private:
   size_t index_of(const Allocation *allocation) const
   {
      for (size_t i = 1; i < reference_count; ++i) {
         if (references[i].allocation == allocation)
            return i;
      }
      return reference_count;
   }

   void add(RenderReference reference)
   {
      const size_t i = index_of(reference.allocation);
      if (i == reference_count)
         references[reference_count++] = reference;
      else
         references[i].access |= reference.access;
   }

   HRESULT append(const uint32_t *packet, size_t count, RenderReference write, RenderReference read = {},
                  RenderReference index = {})
   {
      if (!count || count > commands.size())
         return DXGI_ERROR_UNSUPPORTED;
      const size_t extra_refs = (index_of(write.allocation) == reference_count) +
                                (read.allocation && index_of(read.allocation) == reference_count) +
                                (index.allocation && index_of(index.allocation) == reference_count);
      if (count > commands.size() - words || extra_refs > references.size() - reference_count) {
         const HRESULT status = submit();
         if (FAILED(status))
            return status;
      }
      add(write);
      if (read.allocation)
         add(read);
      if (index.allocation)
         add(index);
      std::memcpy(commands.data() + words, packet, count * sizeof(uint32_t));
      words += count;
      return S_OK;
   }

   RuntimeQueue &queue;
   std::array<uint32_t, native_page / sizeof(uint32_t)> commands;
   std::array<RenderReference, 5> references;
   size_t words = 0;
   size_t reference_count = 1;
   bool contains_copy = false;
   bool contains_clear = false;
};

inline HRESULT execute_operations(RuntimeQueue &queue, const RuntimeList &list)
{
   GraphicsBatch batch(queue);
   size_t first = 0;
   const auto append_copies = [&](size_t last) {
      while (first < last) {
         const HRESULT status = batch.append(list.copies[first++]);
         if (FAILED(status))
            return status;
      }
      return S_OK;
   };
   for (const auto &operation : list.operations) {
      const HRESULT status = std::visit([&](const auto &command) {
         const HRESULT copied = append_copies(command.preceding_copies);
         return FAILED(copied) ? copied : batch.append(command);
      }, operation);
      if (FAILED(status))
         return status;
   }
   const HRESULT status = append_copies(list.copies.size());
   return FAILED(status) ? status : batch.submit();
}

}
