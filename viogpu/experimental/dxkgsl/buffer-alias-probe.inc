/* SPDX-License-Identifier: MIT */
// Real WDK/KMT probe: no adapter.cpp implementation types are used here.
// Pair this probe with the separately qualified copy-profile alias DLL.
bool buffer_alias_and_read(Runtime &runtime, D3D12DDI_HDEVICE device,
                           const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core,
                           const D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 &commands,
                           const D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 &queue_funcs)
{
   constexpr UINT alignment = 65536, backing_bytes = 4 * alignment;
   constexpr UINT capture_offset = 2 * alignment, logical_bytes = 4096;
   constexpr UINT source_offsets[]{128, 2048}, destination_offsets[]{256, 2304}, lengths[]{1024, 512};
   constexpr uint32_t guard = 0x6dcaf035;
   const bool shared = runtime.shared_alias_copy;
   const bool barriers = runtime.barrier_alias_copy;
   if (barriers && !commands.pfnResourceBarrier)
      return false;
   const auto pattern = [](UINT index) { return 0x195ab307u ^ (index * 0x9e3779b9u); };
   if (!core.pfnCheckResourceVirtualAddress || !core.pfnCheckExistingResourceAllocationInfo ||
       !core.pfnCheckSubresourceInfo || !core.pfnCheckResourceAllocationHandle)
      return false;

   D3D12DDIARG_CREATERESOURCE_0003 buffer{};
   buffer.ResourceType = D3D12DDI_RT_BUFFER;
   buffer.Width = backing_bytes;
   buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
   buffer.Layout = D3D12DDI_TL_ROW_MAJOR;
   D3D12DDIARG_CREATEHEAP_0001 desc{};
   desc.ByteSize = UINT64_MAX;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   const auto sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, &desc, &buffer);
   if (!sizes.Heap || !sizes.Resource)
      return false;
   Storage heaps[]{storage(sizes.Heap), storage(sizes.Heap)};
   Storage parents[]{storage(sizes.Resource), storage(sizes.Resource)};
   Storage aliases[4];
   bool parents_created[2]{}, aliases_created[4]{};
   D3DKMT_HANDLE allocations[2]{};
   UINT64 addresses[2]{};
   bool pass = true;
   for (UINT i = 0; i < 2 && pass; ++i) {
      buffer.InitialResourceState = i ? D3D12DDI_RESOURCE_STATE_COPY_DEST : D3D12DDI_RESOURCE_STATE_COPY_SOURCE;
      const auto result = core.pfnCreateHeapAndResource(device, &desc, {heaps[i].data()}, {&parents[i]},
                                                       &buffer, nullptr, {parents[i].data()});
      parents_created[i] = result == S_OK;
      void *map = nullptr;
      const auto mapped = parents_created[i] ? core.pfnMapHeap(device, {heaps[i].data()}, &map) : result;
      pass = parents_created[i] && mapped == S_OK && map;
      if (pass)
         for (UINT word = 0; word < backing_bytes / 4; ++word)
            static_cast<uint32_t *>(map)[word] = i ? guard : pattern(word);
      if (mapped == S_OK)
         core.pfnUnmapHeap(device, {heaps[i].data()});
      if (parents_created[i]) {
         addresses[i] = core.pfnCheckResourceVirtualAddress(device, {parents[i].data()});
         allocations[i] = core.pfnCheckResourceAllocationHandle(device, {parents[i].data()});
         pass = pass && addresses[i] && allocations[i];
      }
      std::printf("Alias parent[%u] create=0x%08lx map=0x%08lx allocation=%u va=0x%llx\n", i,
                  static_cast<unsigned long>(result), static_cast<unsigned long>(mapped), allocations[i],
                  static_cast<unsigned long long>(addresses[i]));
   }
   for (UINT i = 0; i < 4 && pass; ++i) {
      const UINT parent_index = i / 2;
      const bool nested = i & 1;
      auto child = buffer;
      child.Width = nested ? logical_bytes : 2 * alignment + logical_bytes;
      child.InitialResourceState = parent_index ? D3D12DDI_RESOURCE_STATE_COPY_DEST : D3D12DDI_RESOURCE_STATE_COPY_SOURCE;
      child.ReuseBufferGPUVA.BaseAddress.UMD = {
         {nested ? aliases[i - 1].data() : parents[parent_index].data()}, alignment};
      const auto child_sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, nullptr, &child);
      pass = !child_sizes.Heap && child_sizes.Resource;
      if (!pass) {
         std::printf("Alias[%u] resource-only private size unavailable\n", i);
         break;
      }
      aliases[i] = storage(child_sizes.Resource);
      const auto result = core.pfnCreateHeapAndResource(device, nullptr, {}, {&aliases[i]},
                                                       &child, nullptr, {aliases[i].data()});
      aliases_created[i] = result == S_OK;
      const auto address = aliases_created[i]
         ? core.pfnCheckResourceVirtualAddress(device, {aliases[i].data()}) : 0;
      pass = result == S_OK && address == addresses[parent_index] + (nested ? capture_offset : alignment) &&
         runtime.allocated == 2 && runtime.released == 0 && runtime.resources.size() == 2;
      std::printf("Alias[%u] nested=%u create=0x%08lx va=0x%llx allocations=%u associations=%zu pass=%u\n",
                  i, nested, static_cast<unsigned long>(result), static_cast<unsigned long long>(address),
                  runtime.allocated, runtime.resources.size(), pass);
   }
   Storage prefix;
   bool prefix_created = false;
   if (pass && shared) {
      auto child = buffer;
      child.Width = logical_bytes;
      child.InitialResourceState = D3D12DDI_RESOURCE_STATE_COPY_DEST;
      child.ReuseBufferGPUVA.BaseAddress.UMD = {{parents[0].data()}, 0};
      const auto prefix_sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, nullptr, &child);
      prefix = storage(prefix_sizes.Resource);
      prefix_created = !prefix_sizes.Heap && !prefix.empty() &&
         core.pfnCreateHeapAndResource(device, nullptr, {}, {&prefix}, &child, nullptr, {prefix.data()}) == S_OK;
      pass = prefix_created && commands.pfnResourceCopy &&
         core.pfnCheckResourceAllocationHandle(device, {prefix.data()}) == allocations[0] &&
         core.pfnCheckResourceVirtualAddress(device, {prefix.data()}) == addresses[0];
   }

   bool parents_retired = false;
   if (pass) {
      for (UINT i = 0; i < 2; ++i) {
         core.pfnDestroyHeapAndResource(device, {heaps[i].data()}, {parents[i].data()});
         parents_created[i] = false;
         core.pfnDestroyHeapAndResource(device, {}, {aliases[2 * i].data()});
         aliases_created[2 * i] = false;
         std::memset(heaps[i].data(), 0xa5, heaps[i].size() * sizeof(std::max_align_t));
         std::memset(parents[i].data(), 0xa5, parents[i].size() * sizeof(std::max_align_t));
         std::memset(aliases[2 * i].data(), 0xa5, aliases[2 * i].size() * sizeof(std::max_align_t));
      }
      pass = runtime.released == 0 && runtime.resources.size() == 2 && !runtime.errors;
      for (UINT i = 0; i < 2; ++i) {
         const D3D12DDI_HRESOURCE child{aliases[2 * i + 1].data()};
         D3D12DDI_RESOURCE_ALLOCATION_INFO info{};
         D3DKMT_HANDLE handle = 0;
         core.pfnCheckExistingResourceAllocationInfo(device, child, &info, &handle);
         D3D12DDI_SUBRESOURCE_INFO subresource{};
         core.pfnCheckSubresourceInfo(device, child, 0, &subresource);
         pass = pass && handle == allocations[i] && info.ResourceDataSize == alignment &&
            info.ResourceDataAlignment == alignment && !subresource.Offset &&
            subresource.RowStride == logical_bytes && subresource.DepthStride == logical_bytes &&
            core.pfnCheckResourceVirtualAddress(device, child) == addresses[i] + capture_offset;
      }
      parents_retired = pass;
      std::printf("Alias parents_destroyed_before_submit=1 private_storage_poisoned=1 backing_releases=%u "
                  "metadata=%u\n", runtime.released, pass);
   }

   Queue queue{&runtime};
   D3D12DDIARG_CREATECOMMANDQUEUE_0001 queue_request{};
   queue_request.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
   auto queue_slot = storage(core.pfnCalcPrivateCommandQueueSize(device, &queue_request));
   queue_request.hDrvCommandQueue = {queue_slot.data()};
   queue_request.hRTCommandQueue = {&queue};
   const bool queue_created = pass && !queue_slot.empty() &&
      core.pfnCreateCommandQueue(device, &queue_request) == S_OK;
   D3D12DDIARG_CREATECOMMANDALLOCATOR allocator{};
   allocator.QueueFlags = queue_request.QueueFlags;
   auto allocator_slot = storage(core.pfnCalcPrivateCommandAllocatorSize(device, &allocator));
   allocator.hDrvCommandAllocator = {allocator_slot.data()};
   const bool allocator_created = queue_created && !allocator_slot.empty() &&
      core.pfnCreateCommandAllocator(device, &allocator) == S_OK;
   D3D12DDIARG_CREATE_COMMAND_LIST_0001 list{};
   list.QueueFlags = queue_request.QueueFlags;
   list.hDrvCommandAllocator = allocator.hDrvCommandAllocator;
   list.hRTCommandList = {&runtime};
   const UINT list_count = runtime.split_alias_copies ? 2 : 1;
   const UINT copies_per_list = 2 / list_count;
   const auto list_bytes = core.pfnCalcPrivateCommandListSize(device, &list);
   Storage list_slots[2];
   D3D12DDI_HCOMMANDLIST lists[2]{};
   UINT created_lists = 0;
   while (allocator_created && created_lists < list_count) {
      const UINT index = created_lists;
      list_slots[index] = storage(list_bytes);
      list.hDrvCommandList = {list_slots[index].data()};
      if (list_slots[index].empty() || core.pfnCreateCommandList(device, &list) != S_OK)
         break;
      lists[created_lists++] = list.hDrvCommandList;
      if (shared) {
         commands.pfnResourceCopy(list.hDrvCommandList, {prefix.data()}, {aliases[1].data()});
         if (barriers) {
            D3D12DDIARG_RESOURCE_BARRIER_0003 transition{};
            transition.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
            transition.Transition = {{prefix.data()}, UINT32_MAX,
               D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE};
            commands.pfnResourceBarrier(list.hDrvCommandList, 1, &transition);
            for (UINT i = 0; i < 2; ++i) {
               const D3D12DDIARG_BUFFER_PLACEMENT from{{{{prefix.data()}, source_offsets[i]}}};
               const D3D12DDIARG_BUFFER_PLACEMENT to{{{{aliases[3].data()}, destination_offsets[i]}}};
               commands.pfnCopyBufferRegion(list.hDrvCommandList, to, from, lengths[i]);
            }
            transition.Transition.Subresource = 0;
            transition.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COPY_SOURCE;
            transition.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COPY_DEST;
            commands.pfnResourceBarrier(list.hDrvCommandList, 1, &transition);
         }
      } else {
         for (UINT i = index * copies_per_list; i < (index + 1) * copies_per_list; ++i) {
            const D3D12DDIARG_BUFFER_PLACEMENT from{{{{aliases[1].data()}, source_offsets[i]}}};
            const D3D12DDIARG_BUFFER_PLACEMENT to{{{{aliases[3].data()}, destination_offsets[i]}}};
            commands.pfnCopyBufferRegion(list.hDrvCommandList, to, from, lengths[i]);
         }
      }
      commands.pfnCloseCommandList(list.hDrvCommandList);
   }
   const bool list_created = created_lists == list_count;
   const UINT expected_submissions = barriers ? 2u : 1u;
   const UINT expected_last_packets = shared && !barriers ? 1u : 2u;
   const UINT expected_notifications = runtime.use_events ? expected_submissions : 0u;
   bool copied = false, exact = false;
   UINT mismatch_count = 0;
   if (list_created) {
      if (!runtime.errors)
         queue_funcs.pfnExecuteCommandLists(queue_request.hDrvCommandQueue, list_count, lists);
      copied = !runtime.errors && queue.rendered == expected_submissions && queue.retired == expected_submissions &&
         queue.last_indirect_bytes == expected_last_packets * sizeof(droidvm::adreno::BufferCopyPacket) &&
         queue.notifications == expected_notifications &&
         queue.native.ContextId == runtime.owner.native.ContextId;
      exact = copied;
      // The parents and their heap handles are gone. Query actual retained BOs
      // through KMT to read every byte, independently of the UMD alias mapping.
      for (UINT allocation_index = 0; allocation_index < 2; ++allocation_index) {
         D3DDDICB_LOCK2 mapping{};
         mapping.hAllocation = allocations[allocation_index];
         const auto mapped = copied ? lock(&runtime, &mapping) : E_FAIL;
         exact = mapped == S_OK && mapping.pData && exact;
         if (mapped == S_OK && mapping.pData) {
            const auto *words = static_cast<const uint32_t *>(mapping.pData);
            for (UINT word = 0; word < backing_bytes / 4; ++word) {
               const UINT byte = word * 4;
               uint32_t expected = allocation_index ? guard : pattern(word);
               if (shared && !allocation_index && byte < logical_bytes)
                  expected = pattern((capture_offset + byte) / 4);
               if ((!shared || barriers) && allocation_index)
                  for (UINT i = 0; i < 2; ++i)
                     if (byte >= capture_offset + destination_offsets[i] &&
                         byte - (capture_offset + destination_offsets[i]) < lengths[i])
                        expected = pattern((capture_offset + source_offsets[i] +
                           byte - (capture_offset + destination_offsets[i])) / 4);
               if (words[word] != expected) {
                  if (mismatch_count++ < 8)
                     std::printf("Alias readback backing=%u byte=%u actual=%08x expected=%08x\n",
                                 allocation_index, byte, words[word], expected);
                  exact = false;
               }
            }
         }
         if (mapped == S_OK) {
            const D3DDDICB_UNLOCK2 release{allocations[allocation_index]};
            exact = unlock(&runtime, &release) == S_OK && exact;
         }
      }
   }
   while (created_lists)
      core.pfnDestroyCommandList(device, lists[--created_lists]);
   if (allocator_created)
      core.pfnDestroyCommandAllocator(device, allocator.hDrvCommandAllocator);
   if (queue_created)
      core.pfnDestroyCommandQueue(device, queue_request.hDrvCommandQueue);
   const bool queue_closed = queue_created && queue.created == 1 && queue.destroyed == 1 && !queue.kernel_context;
   if (prefix_created)
      core.pfnDestroyHeapAndResource(device, {}, {prefix.data()});
   for (UINT i = 4; i-- > 0;)
      if (aliases_created[i])
         core.pfnDestroyHeapAndResource(device, {}, {aliases[i].data()});
   for (UINT i = 2; i-- > 0;)
      if (parents_created[i])
         core.pfnDestroyHeapAndResource(device, {heaps[i].data()}, {parents[i].data()});
   pass = pass && parents_retired && list_created && copied && exact && queue_closed &&
      runtime.allocated == 3 && runtime.released == 3 && runtime.resources.empty() && !runtime.errors;
   if (barriers) {
      std::printf("Alias barriers=2 dependent_copy_bytes=1536 backing_bytes_checked=%u mismatches=%u "
                  "rendered=%u retired=%u parent_before_submit=%u queue_cleanup=%u pass=%u\n",
                  2 * backing_bytes, mismatch_count, queue.rendered, queue.retired,
                  parents_retired, queue_closed, pass);
      return pass;
   }
   if (shared) {
      std::printf("Shared allocation GPU copy bytes=%u backing_bytes_checked=%u mismatches=%u "
                  "rendered=%u retired=%u parent_before_submit=%u queue_cleanup=%u pass=%u\n",
                  logical_bytes, 2 * backing_bytes, mismatch_count, queue.rendered, queue.retired,
                  parents_retired, queue_closed, pass);
      return pass;
   }
   if (runtime.split_alias_copies)
      std::printf("Alias copy command_lists=%u\n", list_created ? list_count : 0);
   std::printf("Alias GPU copy bytes=1536 backing_bytes_checked=%u guard_bytes=%u source_unchanged=%u "
               "mismatches=%u rendered=%u retired=%u events=%u completion_queries=%u "
               "parent_before_submit=%u queue_cleanup=%u pass=%u\n",
               2 * backing_bytes, backing_bytes - 1536, exact, mismatch_count,
               queue.rendered, queue.retired, queue.notifications, queue.completion_queries,
               parents_retired, queue_closed, pass);
   return pass;
}
