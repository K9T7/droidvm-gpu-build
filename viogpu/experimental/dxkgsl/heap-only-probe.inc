/* SPDX-License-Identifier: MIT */
bool independent_heaps(Runtime &runtime, D3D12DDI_HDEVICE device,
                       const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core)
{
   constexpr UINT bytes = 65536;
   const auto pattern = [](UINT index) { return 0x7391ac05u ^ (index * 0x9e3779b9u); };
   D3D12DDIARG_CREATEHEAP_0001 desc{};
   desc.ByteSize = bytes;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   const auto sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, &desc, nullptr);
   auto bad_desc = desc;
   bad_desc.ByteSize = UINT64_MAX;
   const auto infer = core.pfnCalcPrivateHeapAndResourceSizes(device, &bad_desc, nullptr);
   bad_desc.ByteSize = bytes - 1;
   const auto unaligned = core.pfnCalcPrivateHeapAndResourceSizes(device, &bad_desc, nullptr);
   if (!sizes.Heap || sizes.Resource || infer.Heap || infer.Resource || unaligned.Heap || unaligned.Resource)
      return false;

   Storage slots[]{storage(sizes.Heap), storage(sizes.Heap)};
   const D3D12DDI_HHEAP heaps[]{{slots[0].data()}, {slots[1].data()}};
   bool created[2]{};
   bool pass = true;
   for (UINT i = 0; i < 2; ++i) {
      desc.ByteSize = bytes * (i + 1);
      const HRESULT status = core.pfnCreateHeapAndResource(device, &desc, heaps[i], {}, nullptr, nullptr, {});
      created[i] = status == S_OK;
      pass = created[i] && pass;
      std::printf("Independent heap[%u] bytes=%llu status=0x%08lx\n", i,
                  static_cast<unsigned long long>(desc.ByteSize), static_cast<unsigned long>(status));
   }
   pass = pass && runtime.resources.empty() && runtime.individual_allocations.size() == 2 &&
      runtime.individual_created == 2 && runtime.allocated == 2;
   if (pass) {
      const auto duplicate = core.pfnCreateHeapAndResource(device, &desc, heaps[0], {}, nullptr, nullptr, {});
      const auto with_runtime = core.pfnCreateHeapAndResource(device, &desc, heaps[0], {&slots[0]}, nullptr, nullptr, {});
      const auto with_resource = core.pfnCreateHeapAndResource(device, &desc, heaps[0], {}, nullptr, nullptr,
                                                              {slots[1].data()});
      pass = duplicate == E_INVALIDARG && with_runtime == E_INVALIDARG && with_resource == E_INVALIDARG &&
         runtime.allocated == 2;
      const auto before = runtime.errors;
      core.pfnDestroyHeapAndResource(device, heaps[0], {slots[1].data()});
      const bool rejected = runtime.errors == before + 1 && runtime.released == 0;
      if (rejected)
         runtime.errors = before;
      pass = pass && rejected;
      std::printf("Independent heap invalid duplicate=0x%08lx runtime=0x%08lx resource=0x%08lx destroy=%u\n",
                  static_cast<unsigned long>(duplicate), static_cast<unsigned long>(with_runtime),
                  static_cast<unsigned long>(with_resource), rejected);
   }

   for (UINT i = 0; pass && i < 2; ++i) {
      void *map = nullptr, *again = nullptr;
      const auto mapped = core.pfnMapHeap(device, heaps[i], &map);
      const auto nested = core.pfnMapHeap(device, heaps[i], &again);
      bool exact = mapped == S_OK && nested == S_OK && map && map == again;
      if (exact)
         for (UINT word = 0; word < bytes * (i + 1) / 4; ++word)
            static_cast<uint32_t *>(map)[word] = pattern(word + i);
      const D3D12DDI_HANDLE_AND_TYPE objects[]{
         {heaps[i].pDrvPrivate, D3D12DDI_HT_HEAP}, {heaps[i].pDrvPrivate, D3D12DDI_HT_HEAP}};
      const D3D12DDIARG_EVICT evict{2, objects, {}};
      const auto locked = core.pfnEvict(device, &evict);
      if (mapped == S_OK)
         core.pfnUnmapHeap(device, heaps[i]);
      if (nested == S_OK)
         core.pfnUnmapHeap(device, heaps[i]);
      const auto evicted_before = runtime.evicted;
      const auto evicted = core.pfnEvict(device, &evict);
      const auto unavailable = core.pfnMapHeap(device, heaps[i], &map);
      if (unavailable == S_OK)
         core.pfnUnmapHeap(device, heaps[i]);
      exact = exact && locked == DXGI_ERROR_INVALID_CALL && evicted == S_OK &&
         runtime.evicted == evicted_before + 1 && unavailable == DXGI_ERROR_INVALID_CALL && !map;

      D3DDDICB_CREATEPAGINGQUEUE paging{};
      paging.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
      const auto paging_created = create_paging(&runtime, &paging);
      const D3D12DDI_HRTPAGINGQUEUE runtime_paging{&paging};
      UINT64 fence = 0;
      D3D12DDIARG_MAKERESIDENT_0001 request{1, &runtime_paging, 2, objects, {}, &fence, 0};
      const auto paged_before = runtime.paged;
      const auto paged = paging_created == S_OK ? core.pfnMakeResident(device, &request) : paging_created;
      auto waited = paged;
      if (paged == E_PENDING && request.WaitMask == 1 && fence) {
         D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait{};
         wait.ObjectCount = 1;
         wait.ObjectHandleArray = &paging.hSyncObject;
         wait.FenceValueArray = &fence;
         waited = wait_paging(&runtime, &wait);
      }
      exact = exact && waited == S_OK && runtime.paged == paged_before + 1;
      if (core.pfnMapHeap(device, heaps[i], &map) == S_OK && map) {
         for (UINT word = 0; word < bytes * (i + 1) / 4; ++word)
            exact = (static_cast<const uint32_t *>(map)[word] == pattern(word + i)) && exact;
         core.pfnUnmapHeap(device, heaps[i]);
      } else {
         exact = false;
      }
      if (paging.hPagingQueue) {
         const D3DDDI_DESTROYPAGINGQUEUE release{paging.hPagingQueue};
         exact = destroy_paging(&runtime, &release) == S_OK && exact;
      }
      std::printf("Independent heap[%u] nested_map=%u locked_evict=0x%08lx evicted=0x%08lx "
                  "map_evicted=0x%08lx make=0x%08lx wait=0x%08lx readback=%u\n", i,
                  mapped == S_OK && nested == S_OK && again != nullptr,
                  static_cast<unsigned long>(locked), static_cast<unsigned long>(evicted),
                  static_cast<unsigned long>(unavailable), static_cast<unsigned long>(paged),
                  static_cast<unsigned long>(waited), exact);
      pass = pass && exact;
   }
   for (unsigned i = 2; i-- > 0;)
      if (created[i])
         core.pfnDestroyHeapAndResource(device, heaps[i], {});
   pass = pass && runtime.individual_created == 2 && runtime.individual_released == 2 &&
      runtime.individual_allocations.empty() && runtime.resources.empty();
   std::printf("Independent heap allocation handles created=%u released=%u resource_associations=%zu pass=%u\n",
               runtime.individual_created, runtime.individual_released, runtime.resources.size(), pass);
   return pass;
}
