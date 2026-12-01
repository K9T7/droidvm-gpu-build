/* SPDX-License-Identifier: MIT */
bool run_submit_copy_probe(tu_wddm_device *device, D3DKMT_HANDLE context_handle,
                           const D3DKMT_CREATECONTEXT *created, const VIOGPU_WDDM_CONTEXT_INFO *info)
{
   constexpr uint64_t page_bytes = 4096;
   constexpr uint64_t stride = 65536;
   constexpr uint32_t output_byte = 256;
   constexpr uint32_t sentinel = 0xdeaddead;
   enum { Command, Shader, Output, Count };
   const auto &adapter = device->adapter.private_info;
   if (adapter.ChipId != UINT64_C(0x44050000) || !adapter.HasCachedCoherentMemory ||
       !info->VaStart || info->VaSize < Count * stride || info->VaStart > UINT64_MAX - Count * stride)
      return false;

   tu_wddm_context context{};
   context.device = device;
   context.handle = context_handle;
   context.info = *info;
   context.command_buffer = created->pCommandBuffer;
   context.command_buffer_size = created->CommandBufferSize;
   context.allocation_list = created->pAllocationList;
   context.allocation_list_size = created->AllocationListSize;
   context.patch_location_list = created->pPatchLocationList;
   context.patch_location_list_size = created->PatchLocationListSize;
   tu_wddm_allocation allocations[Count]{};
   bool prepared = true;
   for (unsigned i = 0; i < Count && prepared; ++i) {
      tu_wddm_allocation_desc desc{};
      desc.size = desc.alignment = page_bytes;
      desc.requested_iova = info->VaStart + i * stride;
      desc.flags = VIOGPU_WDDM_ALLOCATION_NATIVE | VIOGPU_WDDM_ALLOCATION_CPU_VISIBLE;
      prepared = tu_wddm_allocation_create(&context, &desc, &allocations[i]);
   }

   uint32_t commands[256]{};
   uint8_t shader[page_bytes]{};
   size_t shader_bytes = 0;
   const uint64_t output_address = allocations[Output].private_info.RequestedIova;
   const size_t words = prepared ? compile_compute_probe(adapter.GpuId, adapter.ChipId,
      output_address + output_byte, allocations[Shader].private_info.RequestedIova, output_address,
      commands, std::size(commands), shader, sizeof(shader), &shader_bytes) : 0;
   printf("Native compute prepared=%u PM4_dwords=%zu shader_bytes=%zu\n",
          static_cast<unsigned>(prepared), words, shader_bytes);
   prepared = words && shader_bytes;
   for (unsigned i = 0; i < Count && prepared; ++i) {
      void *mapped = nullptr;
      prepared = tu_wddm_allocation_lock(&allocations[i], &mapped) && mapped;
      if (!prepared)
         break;
      if (i == Command)
         std::memcpy(mapped, commands, words * sizeof(uint32_t));
      if (i == Shader)
         std::memcpy(mapped, shader, shader_bytes);
      if (i == Output) {
         auto *out = static_cast<uint32_t *>(mapped);
         std::fill_n(out, page_bytes / sizeof(uint32_t), sentinel);
         out[0] = 0;
      }
      prepared = tu_wddm_allocation_unlock(&allocations[i]);
   }

   bool submitted = false;
   bool retired = false;
   bool exact = false;
   if (prepared) {
      const auto packet = droidvm::adreno::make_copy_submission(info->SubmitQueueId, 1, words * sizeof(uint32_t));
      tu_wddm_render_reference references[Count]{};
      for (unsigned i = 0; i < Count; ++i) {
         references[i].allocation = &allocations[i];
         references[i].flags = i == Output ? VIOGPU_WDDM_REFERENCE_WRITE : VIOGPU_WDDM_REFERENCE_READ;
         references[i].length = page_bytes;
         references[i].patch_offset = droidvm::adreno::copy_patch_offset(i);
      }
      submitted = tu_wddm_context_render(&context, &packet, sizeof(packet), references, Count);
      retired = submitted && tu_wddm_context_wait_fence(&context, 1, UINT64_C(5000000000));
      printf("Native compute submitted=%u retired=%u\n",
             static_cast<unsigned>(submitted), static_cast<unsigned>(retired));
      void *mapped = nullptr;
      if (retired && tu_wddm_allocation_lock(&allocations[Output], &mapped) && mapped) {
         exact = true;
         const auto *out = static_cast<const uint32_t *>(mapped);
         constexpr uint32_t start = output_byte / sizeof(uint32_t);
         for (uint32_t index = 0; index < page_bytes / sizeof(uint32_t); ++index) {
            const uint32_t expected = index == 0 ? 1 : index - start < 12 ? index - start : sentinel;
            if (out[index] != expected) {
               printf("Native compute mismatch offset=%u value=%08x expected=%08x\n",
                      index * 4, out[index], expected);
               exact = false;
               break;
            }
         }
         exact = tu_wddm_allocation_unlock(&allocations[Output]) && exact;
      }
   }

   bool clean = true;
   for (unsigned i = Count; i-- > 0;) {
      auto &allocation = allocations[i];
      if (allocation.locked)
         clean = tu_wddm_allocation_unlock(&allocation) && clean;
      if (allocation.handle && !allocation.locked)
         clean = destroy_probe_allocation(&allocation) && clean;
      clean = !allocation.handle && clean;
   }
   const bool pass = prepared && submitted && retired && exact && clean;
   printf("Native compute readback words=12 guards=%u cleaned=%u pass=%u\n",
          static_cast<unsigned>(exact), static_cast<unsigned>(clean), static_cast<unsigned>(pass));
   return pass;
}
