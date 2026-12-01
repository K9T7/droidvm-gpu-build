/* SPDX-License-Identifier: MIT */
bool
run_submit_copy_probe(tu_wddm_device *device,
                     D3DKMT_HANDLE context_handle,
                     const D3DKMT_CREATECONTEXT *context_create,
                     const VIOGPU_WDDM_CONTEXT_INFO *context_info)
{
   constexpr uint64_t page_bytes = 4096;
   constexpr uint64_t allocation_stride = 65536;
   constexpr uint32_t source_offset = 128;
   constexpr uint32_t destination_offset = 256;
   constexpr uint32_t copy_bytes = 1024;
   constexpr uint32_t sentinel = 0xcafed00d;
   enum Role { Command, Source, Destination, RoleCount };

   if (!device || !context_handle || !context_create || !context_info ||
       !context_create->pCommandBuffer || !context_create->pAllocationList ||
       !context_create->pPatchLocationList || !context_info->VaStart ||
       context_info->VaSize < RoleCount * allocation_stride ||
       context_info->VaStart > UINT64_MAX - RoleCount * allocation_stride)
      return false;

   tu_wddm_context context{};
   context.device = device;
   context.handle = context_handle;
   context.info = *context_info;
   context.command_buffer = context_create->pCommandBuffer;
   context.command_buffer_size = context_create->CommandBufferSize;
   context.allocation_list = context_create->pAllocationList;
   context.allocation_list_size = context_create->AllocationListSize;
   context.patch_location_list = context_create->pPatchLocationList;
   context.patch_location_list_size = context_create->PatchLocationListSize;

   tu_wddm_allocation allocations[RoleCount]{};
   bool prepared = true;
   for (unsigned role = 0; role < RoleCount; ++role) {
      tu_wddm_allocation_desc desc{};
      desc.size = page_bytes;
      desc.alignment = page_bytes;
      desc.requested_iova = context.info.VaStart + role * allocation_stride;
      desc.flags = VIOGPU_WDDM_ALLOCATION_NATIVE | VIOGPU_WDDM_ALLOCATION_CPU_VISIBLE;
      prepared = tu_wddm_allocation_create(&context, &desc, &allocations[role]);
      printf("  Direct copy allocation role=%u created=%u handle=0x%08x\n",
             role, static_cast<unsigned>(prepared), allocations[role].handle);
      if (!prepared)
         break;
      prepared = allocations[role].private_info.RequestedIova == desc.requested_iova &&
                 allocations[role].vma_size <= allocation_stride;
      if (!prepared)
         break;
   }

   droidvm::adreno::CopyCommandList list{&context};
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 functions{};
   functions.pfnCopyBufferRegion = droidvm::adreno::record_copy;
   functions.pfnCloseCommandList = droidvm::adreno::close_copy_list;
   functions.pfnResetCommandList = droidvm::adreno::reset_copy_list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_functions{};
   queue_functions.pfnExecuteCommandLists = droidvm::adreno::execute_copy_lists;
   if (prepared) {
      D3D12DDIARG_BUFFER_PLACEMENT src{}, dst{};
      src.BaseAddress.UMD.hResource = {&allocations[Source]};
      src.BaseAddress.UMD.Offset = source_offset;
      dst.BaseAddress.UMD.hResource = {&allocations[Destination]};
      dst.BaseAddress.UMD.Offset = destination_offset;
      functions.pfnCopyBufferRegion({&list}, dst, src, copy_bytes);
      functions.pfnCloseCommandList({&list});
      prepared = SUCCEEDED(list.status) && list.recorded && list.closed &&
                 list.source == &allocations[Source] && list.destination == &allocations[Destination];
      printf("  Direct copy DDI: recorded=%u status=0x%08lx\n",
             static_cast<unsigned>(prepared), static_cast<unsigned long>(list.status));
   }
   const auto pattern = [](uint32_t index) { return 0x1456bc00u ^ (index * 0x9e3779b9u); };
   for (unsigned role = Source; prepared && role < RoleCount; ++role) {
      void *mapped = nullptr;
      prepared = tu_wddm_allocation_lock(&allocations[role], &mapped) && mapped;
      if (!prepared)
         break;
      auto *words = static_cast<uint32_t *>(mapped);
      for (uint32_t i = 0; i < page_bytes / sizeof(*words); ++i)
         words[i] = role == Source ? pattern(i) : sentinel;
      prepared = tu_wddm_allocation_unlock(&allocations[role]);
   }

   bool submitted = false;
   bool retired = false;
   bool exact = false;
   if (prepared) {
      droidvm::adreno::CopyQueue queue{&context, &allocations[Command]};
      const D3D12DDI_HCOMMANDLIST list_handle{&list};
      queue_functions.pfnExecuteCommandLists({&queue}, 1, &list_handle);
      submitted = queue.submitted != 0;
      retired = SUCCEEDED(queue.status) && queue.completed == queue.submitted;
      printf("  Direct copy ExecuteCommandLists: submitted=%u retired=%u fence=%u status=0x%08lx\n",
             static_cast<unsigned>(submitted), static_cast<unsigned>(retired),
             queue.completed, static_cast<unsigned long>(queue.status));
      if (retired) {
         functions.pfnResetCommandList({&list}, nullptr);
         retired = !list.recorded && !list.closed && SUCCEEDED(list.status);
      }
      void *mapped = nullptr;
      if (retired && tu_wddm_allocation_lock(&allocations[Destination], &mapped) && mapped) {
         exact = true;
         const auto *words = static_cast<const uint32_t *>(mapped);
         for (uint32_t i = 0; i < page_bytes / sizeof(*words); ++i) {
            const uint32_t copy_index = i - destination_offset / sizeof(*words);
            const uint32_t expected = copy_index < copy_bytes / sizeof(*words) ? pattern(source_offset / sizeof(*words) + copy_index) : sentinel;
            if (words[i] != expected) {
               printf("  Direct copy mismatch at byte=%u got=%08x expected=%08x\n",
                      i * static_cast<uint32_t>(sizeof(*words)), words[i], expected);
               exact = false;
               break;
            }
         }
         exact = tu_wddm_allocation_unlock(&allocations[Destination]) && exact;
      }
   }

   bool cleaned = true;
   for (unsigned role = RoleCount; role-- > 0;) {
      auto &allocation = allocations[role];
      if (allocation.locked)
         cleaned = tu_wddm_allocation_unlock(&allocation) && cleaned;
      if (allocation.handle && !allocation.locked)
         cleaned = destroy_probe_allocation(&allocation) && cleaned;
      cleaned = !allocation.handle && cleaned;
   }
   printf("  Direct copy readback: bytes=%u page_guards=%u cleaned=%u pass=%u\n",
          copy_bytes, static_cast<unsigned>(exact), static_cast<unsigned>(cleaned),
          static_cast<unsigned>(prepared && submitted && retired && exact && cleaned));
   return prepared && submitted && retired && exact && cleaned;
}
